// Torrador de café - firmware v0.3
// HW_POPPER (ESP32-C3, placa da pipoqueira): MAX6675 (BT) + motor 24 V pelo relé K1 +
//   resistência pelo MOC3043/BTA41 (alimentados pelo +24V_MOT) + buzzer. Mapas em scheme/.
// Outras placas: ESP32/ESP32-S3 + MAX31855/MAX6675 (BT/ET) + SSR + módulo de ângulo de fase (fan).
//
// REGRA DE OURO: a resistência só liga com a fan ligada (>= FAN_MIN_PCT_FOR_HEAT), com a fan
// confirmada (zero-cross presente, ou +24V_MOT medido no ADC) e depois do tempo de aceleração.
// Essa checagem é feita tanto na lógica de controle quanto em setHeater(), o único ponto que
// escreve no pino da resistência.

#include <Arduino.h>
#include <driver/gpio.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <esp_timer.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include "config.h"
#if OTA_ENABLED
#include <ArduinoOTA.h>
#endif
#include "web_page.h"

// ---------------- Termopares ----------------
struct Thermo {
  const char *name;
  int cs;
  float c = NAN;        // última leitura boa
  uint8_t fault = 0;    // bits: 1=aberto, 2=curto GND, 4=curto VCC, 0x80=sem comunicação
  uint8_t badCount = 0;
  uint32_t raw = 0;     // última palavra lida do MAX31855 (diagnóstico)
  bool valid() const { return badCount < TC_FAULT_COUNT && !isnan(c); }
};
Thermo bt{"BT", PIN_TC_CS_BT};
Thermo et{"ET", PIN_TC_CS_ET};

// ---------------- Fan ----------------
#if HW_POPPER
// Motor 24 V liga/desliga pelo relé K1; o +24V_MOT é lido no ADC para confirmar
static bool motorPin = false;         // K1 acionado
static uint32_t heaterOffMs = 0;      // quando o MOC foi desligado pela última vez
static uint32_t motorOffMs = 0;       // quando o K1 foi desligado pela última vez
static uint32_t motorOnMs = 0;        // quando o K1 foi ligado pela última vez
static float vmotV = 0;               // tensão do +24V_MOT (V)
static uint32_t vmotOkSince = 0;      // desde quando o +24V_MOT está presente (0 = ausente)
static uint32_t vmotStuckSince = 0;   // +24V_MOT presente com o K1 desligado
#else
// Ângulo de fase
static esp_timer_handle_t fireTimer, gateOffTimer;
static volatile int64_t zcLastUs = 0;
static volatile uint32_t zcCount = 0;
static volatile uint32_t fanDelayUs = 0;   // 0 = fan desligada
#endif
static float zcHz = 0;

// ---------------- Estado / comandos ----------------
enum Mode { MODE_MANUAL, MODE_AUTO, MODE_PROFILE, MODE_ROUTINE };
struct {
  uint8_t fanReq = 0;      // fan pedida pelo usuário (%) - no modo perfil, vem do perfil
  bool heatOn = false;     // resistência armada
  Mode mode = MODE_MANUAL;
  uint8_t powerReq = 0;    // potência manual (%)
  float setpoint = 200;    // alvo do BT no modo auto (°C)
} cmd;

uint8_t fanOut = 0;          // fan efetivamente aplicada
float heatOutPct = 0;        // potência efetivamente aplicada
float spNow = NAN;           // alvo de BT em uso (auto/perfil)
bool heaterPin = false;
bool faultLatched = false;
String faultMsg;
const char *blockMsg = nullptr;
uint32_t fanOnSince = 0;     // quando a fan passou do mínimo
uint32_t heaterLastOnMs = 0;
bool heaterEverOn = false;
uint32_t lastClientMs = 0;
static volatile uint32_t ctrlAliveMs = 0;   // última volta completa do controle (vigia da resistência)
static const char *resetWhy = "";           // motivo do último reset, se foi anormal (vazio = normal)
float pidInteg = 0, pidLastInput = NAN;

// ---------------- Perfil ativo ----------------
struct ProfPt { uint16_t t; float bt; uint8_t fan; };
struct Profile {
  String id, name;
  float preheat = NAN, ror = NAN;   // parâmetros da rotina de torra (NAN = o perfil não define)
  ProfPt pts[PROFILE_MAX_PTS];
  uint8_t n = 0;
} prof;

// ---------------- Rotina de torra ----------------
enum Phase { PH_OFF, PH_PREHEAT, PH_READY, PH_ROAST, PH_COOL, PH_DONE };
struct RoutineCfg {
  float preheat = RT_PREHEAT_C, ror = RT_ROR_C_MIN, final_ = RT_FINAL_C, coolEnd = RT_COOL_END_C, drop = RT_CHARGE_DROP_C;
  uint8_t fan = RT_FAN_PCT, fanCool = RT_FAN_COOL_PCT;
} rcfg;
struct {
  Phase ph = PH_OFF;
  uint32_t phaseMs = 0;
  uint32_t lastMs = 0;
  float sp = NAN;                          // alvo de BT da rotina (NAN = sem alvo)
  float hist[RT_CHARGE_WINDOW_S];          // BT do último RT_CHARGE_WINDOW_S s (1 por segundo)
  uint8_t histN = 0, histI = 0;
  uint32_t histMs = 0;
  bool tp = false;                         // virada (turning point) já detectada
  float minBt = NAN;                       // menor BT depois da carga
  uint32_t tpS = 0;
  String alert;                            // último aviso
  uint32_t alertId = 0;                    // muda a cada aviso (a página toca o alarme)
} rt;

// ---------------- Registro da torra ----------------
#define NO_VAL INT16_MIN
struct LogPt { uint16_t t; int16_t bt, et, sp; uint8_t heat, fan; };   // temperaturas em décimos de °C
static LogPt roastLog[ROAST_LOG_MAX];
uint16_t roastN = 0;
uint32_t roastId = 0;          // muda a cada torra nova (a página usa para recomeçar o gráfico)
bool roasting = false;
bool profileDone = false;
uint32_t roastStartMs = 0;
uint32_t roastLastLogMs = 0;
String roastProfile;

WebServer server(80);

// =================================================================
// Buzzer (só HW_POPPER): bipes curtos sem travar o loop
// =================================================================
static uint8_t buzzLeft = 0;      // bipes que faltam

static void beep(uint8_t n) {
  if (!HW_POPPER || n <= buzzLeft) return;
  buzzLeft = n;
}

static void buzzerLoop() {
#ifdef PIN_BUZZER
  static bool buzzOn = false;
  static uint32_t buzzMs = 0;
  uint32_t now = millis();
  if (buzzOn) {
    if (now - buzzMs < 150) return;
    digitalWrite(PIN_BUZZER, LOW);
    buzzOn = false;
    buzzMs = now;
  } else if (buzzLeft && now - buzzMs >= 150) {
    digitalWrite(PIN_BUZZER, HIGH);
    buzzOn = true;
    buzzMs = now;
    buzzLeft--;
  }
#endif
}

#if HW_POPPER
// =================================================================
// Fan = motor 24 V (relé K1). A ordem de ligar/desligar protege o K2:
// liga: K1 -> +24V_MOT confirmado no ADC há VMOT_SETTLE_MS -> MOC liberado (fanSafeForHeat)
// desliga: MOC em LOW -> espera MOTOR_OFF_DELAY_MS -> K1 desliga (motorUpdate)
// =================================================================
static void writeMotor(bool on) {
  digitalWrite(PIN_MOTOR, on ? RELAY_ON_LEVEL : !RELAY_ON_LEVEL);
  if (motorPin && !on) motorOffMs = millis();
  if (!motorPin && on) motorOnMs = millis();
  motorPin = on;
}

static void readVmot() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (now - last < 20) return;
  last = now;
  uint32_t mv = 0;
  for (int i = 0; i < 4; i++) mv += analogReadMilliVolts(PIN_VMOT);
  mv /= 4;
  vmotV = mv * VMOT_DIVIDER / 1000.0f;
  if (mv >= VMOT_MIN_MV) {
    if (!vmotOkSince) vmotOkSince = now | 1;
  } else {
    vmotOkSince = 0;
  }
}

// Equivalente do zero-cross: K1 ligado e +24V_MOT presente há VMOT_SETTLE_MS (tempo do K2 fechar),
// contado a partir do mais recente entre o K1 ligar e a tensão aparecer (o motor girando por
// inércia também gera tensão, sem o K2 estar fechado)
static bool zcOk() {
  if (!motorPin || !vmotOkSince) return false;
  uint32_t now = millis();
  return now - vmotOkSince >= VMOT_SETTLE_MS && now - motorOnMs >= VMOT_SETTLE_MS;
}

static void setFan(uint8_t pct) {
  if (LOGGER_ONLY) pct = 0;   // modo só registro: o motor nunca é acionado
  fanOut = pct ? 100 : 0;     // motor só liga/desliga; o pino é escrito em motorUpdate()
  if (fanOut >= FAN_MIN_PCT_FOR_HEAT) {
    if (!fanOnSince) fanOnSince = millis() | 1;
  } else {
    fanOnSince = 0;
  }
}

static void setHeater(bool on);

static void motorUpdate() {
  bool want = fanOut > 0;
  if (want && !motorPin) {
    writeMotor(true);
  } else if (!want && motorPin) {
    setHeater(false);   // já estaria desligado (fanSafeForHeat), mas garante a ordem
    if (millis() - heaterOffMs >= MOTOR_OFF_DELAY_MS) writeMotor(false);
  }
}
#else
// =================================================================
// Fan: ISR de zero-cross agenda o disparo do TRIAC com esp_timer
// =================================================================
static void onGateOff(void *) { digitalWrite(PIN_FAN_GATE, LOW); }

static void onFire(void *) {
  digitalWrite(PIN_FAN_GATE, HIGH);
  esp_timer_start_once(gateOffTimer, GATE_PULSE_US);
}

static void IRAM_ATTR onZeroCross() {
  int64_t now = esp_timer_get_time();
  if (now - zcLastUs < ZC_DEBOUNCE_US) return;
  zcLastUs = now;
  zcCount = zcCount + 1;
  uint32_t d = fanDelayUs;
  esp_timer_stop(fireTimer);
  if (d) esp_timer_start_once(fireTimer, d);
}

static bool zcOk() {
  return esp_timer_get_time() - zcLastUs < (int64_t)ZC_TIMEOUT_MS * 1000;
}

static void setFan(uint8_t pct) {
  if (LOGGER_ONLY) pct = 0;   // modo só registro: a fan nunca é acionada
  fanOut = pct;
  if (pct == 0) {
    fanDelayUs = 0;
  } else {
    fanDelayUs = FAN_MAX_DELAY_US - (uint32_t)(pct - 1) * (FAN_MAX_DELAY_US - FAN_MIN_DELAY_US) / 99;
  }
  if (pct >= FAN_MIN_PCT_FOR_HEAT) {
    if (!fanOnSince) fanOnSince = millis() | 1;   // |1 evita o valor 0 (= "desligada")
  } else {
    fanOnSince = 0;
  }
}
#endif

// =================================================================
// Resistência: único ponto de escrita no SSR / MOC, com a trava final
// =================================================================
static bool fanSafeForHeat() {
#if HW_POPPER
  bool fanRunning = motorPin;
#else
  bool fanRunning = fanDelayUs != 0;
#endif
  return fanOut >= FAN_MIN_PCT_FOR_HEAT && fanRunning && zcOk() && !faultLatched;
}

static void setHeater(bool on) {
  if (on && !fanSafeForHeat()) on = false;   // trava redundante: NUNCA aquece sem fan
  if (LOGGER_ONLY) on = false;               // modo só registro: a resistência nunca é acionada
  digitalWrite(PIN_HEATER, on ? HIGH : LOW);
#if HW_POPPER
  if (heaterPin && !on) heaterOffMs = millis();
#endif
  heaterPin = on;
  if (on) {
    heaterLastOnMs = millis();
    heaterEverOn = true;
  }
}

// =================================================================
// MAX6675 / MAX31855 (TC_CHIP em config.h)
// =================================================================
// Leitura por bit-bang (~100 kHz): os dois chips são lentos e só enviam dados, e assim não depende
// do periférico SPI de cada ESP. O bit sai na borda de descida do SCK e é lido com o SCK em alto.
static uint32_t tcShiftIn(int cs, uint8_t bits) {
  uint32_t v = 0;
  digitalWrite(cs, LOW);
  delayMicroseconds(10);   // MAX6675: CS em baixo -> 1º bit válido em até 100 ns; folga
  for (uint8_t i = 0; i < bits; i++) {
    digitalWrite(PIN_TC_SCK, LOW);
    delayMicroseconds(5);
    v = (v << 1) | (digitalRead(PIN_TC_MISO) ? 1 : 0);
    digitalWrite(PIN_TC_SCK, HIGH);
    delayMicroseconds(5);
  }
  digitalWrite(PIN_TC_SCK, LOW);
  digitalWrite(cs, HIGH);
  return v;
}

static void readThermo(Thermo &t) {
  uint32_t v = tcShiftIn(t.cs, TC_CHIP == 6675 ? 16 : 32);
  t.raw = v;

  if (TC_CHIP == 6675) {
    // MAX6675: D15 = 0, D14..D3 = temperatura (0,25 °C/LSB, 0 a 1023 °C), D2 = termopar aberto, D1 = 0
    // 0x0000 = SO sem nada puxando (módulo solto/sem 3V3): sem pull-up passaria por 0 °C válido
    if (v == 0 || v == 0xFFFF || (v & 0x8002)) {
      t.fault = 0x80;
    } else if (v & 0x04) {
      t.fault = 0x01;
    } else {
      t.fault = 0;
      t.c = (v >> 3) * 0.25f;
      t.badCount = 0;
      return;
    }
  } else if (v == 0 || v == 0xFFFFFFFF) {
    t.fault = 0x80;
  } else if (v & 0x10000) {
    t.fault = v & 0x07;
  } else {
    t.fault = 0;
    t.c = ((int16_t)(v >> 16) >> 2) * 0.25f;   // 14 bits com sinal, 0,25 °C/LSB
    t.badCount = 0;
    return;
  }
  // Falha: tolera algumas leituras ruins (ruído do chaveamento) antes de invalidar
  if (t.badCount < 255) t.badCount++;
}

static const char *thermoFaultStr(const Thermo &t) {
  if (t.valid()) return "";
  if (t.fault & 0x80) return "sem comunicação";
  if (t.fault & 0x01) return "termopar aberto";
  if (t.fault & 0x02) return "curto com GND";
  if (t.fault & 0x04) return "curto com VCC";
  return "sem leitura";
}

// =================================================================
// Perfis (LittleFS, /p/<id>.csv)
// Formato: "#name=<nome>" e depois uma linha "segundos,bt,fan" por ponto
// =================================================================
static String profPath(const String &id) { return "/p/" + id + ".csv"; }

static bool validId(const String &id) {
  if (!id.length() || id.length() > 24) return false;
  for (char c : id)
    if (!(isdigit((uint8_t)c) || (c >= 'a' && c <= 'z') || c == '-')) return false;
  return true;
}

static String cleanName(const String &n) {
  String o;
  for (char c : n)
    if ((uint8_t)c >= 32 && c != '"' && c != '\\') o += c;
  o.trim();
  if (o.length() > 40) o = o.substring(0, 40);
  return o;
}

// Letra sem acento para um caractere UTF-8 "Ã + x" (Latin-1), ou 0 se não for letra acentuada
static char unaccent(uint8_t x) {
  static const char map[] = "aaaaaaaceeeeiiiidnooooo/ouuuuyby";   // 0x80-0x9F e 0xA0-0xBF dão a mesma letra
  if (x < 0x80 || x > 0xBF) return 0;
  char c = map[x & 0x1F];
  return c == '/' ? 0 : c;
}

static String slugify(const String &n) {
  String s;
  for (unsigned i = 0; i < n.length(); i++) {
    char c = n[i];
    if ((uint8_t)c == 0xC3 && i + 1 < n.length()) {
      char u = unaccent(n[++i]);
      if (u) c = u;
    }
    if (isalnum((uint8_t)c)) s += (char)tolower(c);
    else if (s.length() && s[s.length() - 1] != '-') s += '-';
  }
  if (s.length() > 24) s = s.substring(0, 24);
  while (s.endsWith("-")) s.remove(s.length() - 1);
  return s.length() ? s : String("perfil");
}

static bool parseProfile(const String &txt, Profile &p, String &err) {
  p.n = 0;
  p.preheat = p.ror = NAN;
  int start = 0;
  while (start < (int)txt.length()) {
    int end = txt.indexOf('\n', start);
    if (end < 0) end = txt.length();
    String line = txt.substring(start, end);
    line.trim();
    start = end + 1;
    if (!line.length()) continue;
    if (line.startsWith("#name=")) { p.name = cleanName(line.substring(6)); continue; }
    if (line.startsWith("#preheat=")) {
      String v = line.substring(9);
      v.trim();
      p.preheat = v.length() ? v.toFloat() : NAN;
      if (!isnan(p.preheat) && !(p.preheat >= 50 && p.preheat <= BT_MAX_C - 10)) { err = "Pré-aquecimento entre 50 e " + String(BT_MAX_C - 10, 0) + " °C"; return false; }
      continue;
    }
    if (line.startsWith("#ror=")) {
      String v = line.substring(5);
      v.trim();
      p.ror = v.length() ? v.toFloat() : NAN;
      if (!isnan(p.ror) && !(p.ror >= 1 && p.ror <= 30)) { err = "RoR entre 1 e 30 °C/min"; return false; }
      continue;
    }
    if (line[0] == '#') continue;

    int t, fan;
    float temp;
    if (sscanf(line.c_str(), "%d,%f,%d", &t, &temp, &fan) != 3) { err = "Linha inválida: " + line; return false; }
    if (p.n >= PROFILE_MAX_PTS) { err = "Máximo de " + String(PROFILE_MAX_PTS) + " pontos"; return false; }
    if (t < 0 || t > ROAST_MAX_S) { err = "Tempo fora da faixa (0 a " + String(ROAST_MAX_S / 60) + " min)"; return false; }
    if (p.n && t <= p.pts[p.n - 1].t) { err = "Os tempos precisam ser crescentes"; return false; }
    if (temp < 0 || temp > BT_MAX_C - 10) { err = "BT precisa estar entre 0 e " + String(BT_MAX_C - 10, 0) + " °C"; return false; }
    if (fan < FAN_MIN_PCT_FOR_HEAT || fan > 100) { err = "Fan precisa estar entre " + String(FAN_MIN_PCT_FOR_HEAT) + " e 100 %"; return false; }
    p.pts[p.n++] = {(uint16_t)t, temp, (uint8_t)fan};
  }
  // A curva (modo Perfil) é opcional se o perfil tiver os parâmetros da rotina
  if (p.n == 1 || (p.n == 0 && isnan(p.preheat) && isnan(p.ror))) {
    err = "O perfil precisa de pelo menos 2 pontos, ou de pré-aquecimento / RoR para a rotina";
    return false;
  }
  return true;
}

static String profileToText(const Profile &p) {
  String s = "#name=" + p.name + "\n";
  if (!isnan(p.preheat)) s += "#preheat=" + String(p.preheat, 1) + "\n";
  if (!isnan(p.ror)) s += "#ror=" + String(p.ror, 1) + "\n";
  for (uint8_t i = 0; i < p.n; i++)
    s += String(p.pts[i].t) + "," + String(p.pts[i].bt, 1) + "," + String(p.pts[i].fan) + "\n";
  return s;
}

static bool loadProfileFile(const String &id, Profile &p) {
  File f = LittleFS.open(profPath(id), "r");
  if (!f) return false;
  String txt = f.readString();
  String err;
  p.id = id;
  p.name = id;
  return parseProfile(txt, p, err);
}

// BT alvo e fan do perfil no instante t (interpolação linear entre os pontos)
static float profileAt(float t, uint8_t *fan) {
  const ProfPt *a = prof.pts, *b = prof.pts;
  for (uint8_t i = 1; i < prof.n && prof.pts[i - 1].t < t; i++) { a = &prof.pts[i - 1]; b = &prof.pts[i]; }
  if (t <= a->t || a == b) { *fan = a->fan; return a->bt; }
  float k = (t - a->t) / (float)(b->t - a->t);
  if (k > 1) k = 1;
  *fan = a->fan + (int)roundf(k * (b->fan - a->fan));
  return a->bt + k * (b->bt - a->bt);
}

// =================================================================
// Torra (registro em RAM, última torra salva em /last.csv)
// =================================================================
static int16_t toLog(float v) { return isnan(v) ? NO_VAL : (int16_t)lroundf(v * 10); }

static void appendLogVal(String &s, int16_t v) {
  if (v != NO_VAL) s += String(v / 10.0f, 1);
}

static void appendLogRow(String &s, const LogPt &p) {
  s += p.t; s += ',';
  appendLogVal(s, p.bt); s += ',';
  appendLogVal(s, p.et); s += ',';
  appendLogVal(s, p.sp); s += ',';
  s += p.heat; s += ',';
  s += p.fan; s += '\n';
}

static void logSample() {
  if (roastN >= ROAST_LOG_MAX) return;
  roastLog[roastN++] = {
    (uint16_t)((millis() - roastStartMs) / 1000),
    toLog(bt.valid() ? bt.c : NAN),
    toLog(USE_ET && et.valid() ? et.c : NAN),
    toLog(spNow),
    (uint8_t)lroundf(heatOutPct),
    fanOut,
  };
}

static void saveLastRoast() {
  File f = LittleFS.open("/last.csv", "w");
  if (!f) { Serial.println("[ERRO] não consegui salvar /last.csv"); return; }
  f.printf("#profile=%s\n#duration=%u\nt,bt,et,sp,heat,fan\n", roastProfile.c_str(), roastLog[roastN - 1].t);
  String chunk;
  for (uint16_t i = 0; i < roastN; i++) {
    appendLogRow(chunk, roastLog[i]);
    if (chunk.length() > 2048) {
      f.print(chunk);
      chunk = "";
      esp_task_wdt_reset();   // gravar uma torra longa pode levar alguns segundos
    }
  }
  f.print(chunk);
  f.close();
  Serial.printf("[TORRA] %u pontos salvos em /last.csv\n", roastN);
}

static void startRoast() {
  roasting = true;
  profileDone = false;
  roastStartMs = millis();
  roastLastLogMs = roastStartMs;
  roastN = 0;
  roastId++;
  roastProfile = cmd.mode == MODE_PROFILE ? prof.name : String();
  pidInteg = 0;
  pidLastInput = NAN;
  if (cmd.mode == MODE_PROFILE) {
    cmd.fanReq = prof.pts[0].fan;
    cmd.heatOn = true;   // as travas continuam valendo: se algo estiver errado, desarma no próximo ciclo
  }
  logSample();
  Serial.printf("[TORRA] início #%u %s\n", (unsigned)roastId, roastProfile.c_str());
}

static uint32_t roastSeconds() { return roasting ? (millis() - roastStartMs) / 1000 : 0; }

static void stopRoast(const char *why) {
  if (!roasting) return;
  roasting = false;
  cmd.heatOn = false;
  heatOutPct = 0;
  setHeater(false);   // desliga antes de gravar na flash
  logSample();
  Serial.printf("[TORRA] fim: %s (%u pontos)\n", why, roastN);
  if (roastN >= ROAST_MIN_SAVE_PTS) saveLastRoast();
}

// =================================================================
// Rotina de torra
// PREHEAT: segura o BT no pré-aquecimento até chegar -> READY (avisa)
// READY:   segura o pré-aquecimento; queda rápida do BT = carga -> ROAST (t = 0 da torra)
// ROAST:   até a virada mantém o alvo do pré-aquecimento (potência alta); depois o alvo
//          sobe a rcfg.ror °C/min a partir do BT da virada. BT >= final -> COOL (avisa)
// COOL:    resistência desligada, fan de resfriamento até rcfg.coolEnd -> DONE (avisa)
// Com LOGGER_ONLY as fases e avisos funcionam igual, mas nada é acionado (só guia).
// =================================================================
static const char *phaseName(Phase p) {
  static const char *n[] = {"off", "preheat", "ready", "roast", "cool", "done"};
  return n[p];
}
static bool routineHeating() { return rt.ph == PH_PREHEAT || rt.ph == PH_READY || rt.ph == PH_ROAST; }
static bool routineActive() { return rt.ph != PH_OFF && rt.ph != PH_DONE; }

// Nome do perfil ativo se os parâmetros da rotina são os dele (senão vazio)
static String routineProfileName() {
  if (!prof.id.length() || (isnan(prof.preheat) && isnan(prof.ror))) return String();
  if (!isnan(prof.preheat) && prof.preheat != rcfg.preheat) return String();
  if (!isnan(prof.ror) && prof.ror != rcfg.ror) return String();
  return prof.name;
}

static void rtAlert(const String &msg) {
  rt.alert = msg;
  rt.alertId++;
  beep(3);
  Serial.printf("[ROTINA] %s\n", msg.c_str());
}

static void rtPhase(Phase p) {
  rt.ph = p;
  rt.phaseMs = millis();
}

static void rtCancel(const String &why) {
  cmd.heatOn = false;
  rt.sp = NAN;
  rtPhase(PH_OFF);
  if (roasting) stopRoast("rotina cancelada");
  cmd.fanReq = 0;   // se ainda estiver quente, coolingRequired() mantém a fan ligada
  rtAlert(why);
}

static void rtToCool(const String &why) {
  cmd.heatOn = false;
  rt.sp = NAN;
  cmd.fanReq = rcfg.fanCool;
  rtPhase(PH_COOL);
  rtAlert(why + (LOGGER_ONLY ? " - desligue o aquecimento e resfrie o café" : " - resfriando"));
}

static void rtCharge() {
  rtPhase(PH_ROAST);
  rt.tp = false;
  rt.minBt = bt.valid() ? bt.c : NAN;
  if (!roasting) startRoast();   // o tempo zero da torra é a carga
  String pn = routineProfileName();
  roastProfile = (pn.length() ? pn + " - rotina " : "Rotina ") + String(rcfg.ror, 1) + " °C/min até " + String(rcfg.final_, 0) + " °C";
  rtAlert("Café colocado - torra iniciada");
}

static const char *routineStart() {
  if (routineActive()) return "A rotina já está em andamento";
  if (roasting) return "Finalize a torra atual antes";
  if (!bt.valid()) return "Termopar BT sem leitura";
  if (!LOGGER_ONLY) {
    if (faultLatched) return "Falha travada - veja o aviso";
    if (!HW_POPPER && !zcOk()) return "Sem zero-cross: módulo da fan sem rede/sinal";
  }
  cmd.mode = MODE_ROUTINE;
  cmd.fanReq = rcfg.fan;
  cmd.heatOn = !LOGGER_ONLY;   // as travas continuam valendo: se algo estiver errado, desarma e a rotina para
  pidInteg = 0;
  pidLastInput = NAN;
  rt.histN = rt.histI = 0;
  rt.sp = rcfg.preheat;
  rtPhase(PH_PREHEAT);
  Serial.printf("[ROTINA] pré-aquecendo até %.0f °C\n", rcfg.preheat);
  return nullptr;
}

static float rtHistMax() {
  float m = -1000;
  for (uint8_t i = 0; i < rt.histN; i++) m = max(m, rt.hist[i]);
  return m;
}

static void routineStep(uint32_t now) {
  if (now - rt.lastMs < 500) return;
  float dt = (now - rt.lastMs) / 1000.0f;
  rt.lastMs = now;
  if (!routineActive()) { rt.sp = NAN; return; }

  bool ok = bt.valid();
  float b = bt.c;
  uint32_t phS = (now - rt.phaseMs) / 1000;

  // Torra encerrada por fora (botão "Finalizar torra" ou tempo máximo): vai para o resfriamento
  if (rt.ph == PH_ROAST && !roasting) { rtToCool("Torra finalizada"); return; }

  // Resistência desarmada (trava, PARAR ou falha) durante o aquecimento: a rotina não religa sozinha
  if (!LOGGER_ONLY && routineHeating() && !cmd.heatOn) {
    String why = blockMsg ? blockMsg : faultLatched ? faultMsg.c_str() : "resistência desligada";
    if (rt.ph == PH_ROAST) rtToCool("Torra interrompida: " + why);
    else rtCancel("Rotina cancelada: " + why);
    return;
  }

  switch (rt.ph) {
    case PH_PREHEAT:
      rt.sp = rcfg.preheat;
      cmd.fanReq = rcfg.fan;
      if (ok && b >= rcfg.preheat - RT_READY_BAND_C) {
        rtPhase(PH_READY);
        rt.histN = rt.histI = 0;
        rtAlert("Pré-aquecido (" + String(b, 0) + " °C) - pode colocar o café");
      } else if (phS >= RT_PREHEAT_MAX_S) {
        rtCancel("Pré-aquecimento não chegou a " + String(rcfg.preheat, 0) + " °C em " + String(RT_PREHEAT_MAX_S / 60) + " min");
      }
      break;

    case PH_READY:
      rt.sp = rcfg.preheat;
      cmd.fanReq = rcfg.fan;
      if (ok && now - rt.histMs >= 1000) {
        rt.histMs = now;
        rt.hist[rt.histI] = b;
        rt.histI = (rt.histI + 1) % RT_CHARGE_WINDOW_S;
        if (rt.histN < RT_CHARGE_WINDOW_S) rt.histN++;
      }
      if (ok && rt.histN && rtHistMax() - b >= rcfg.drop) rtCharge();
      else if (phS >= RT_READY_MAX_S) rtCancel("Café não foi colocado em " + String(RT_READY_MAX_S / 60) + " min - rotina cancelada");
      break;

    case PH_ROAST:
      cmd.fanReq = rcfg.fan;
      if (ok && b >= rcfg.final_) {
        rtToCool("Temperatura final atingida (" + String(b, 1) + " °C)");
        break;
      }
      if (!rt.tp) {
        rt.sp = rcfg.preheat;   // até a virada: mesma referência do pré-aquecimento (potência alta)
        if (ok) {
          if (isnan(rt.minBt) || b < rt.minBt) rt.minBt = b;
          uint32_t rs = roastSeconds();
          if ((rs >= RT_TP_MIN_S && b >= rt.minBt + RT_TP_RISE_C) || rs >= RT_TP_TIMEOUT_S) {
            rt.tp = true;
            rt.tpS = rs;
            rt.sp = b;   // a rampa parte do BT atual
            Serial.printf("[ROTINA] virada em %lu s (mín %.1f °C), rampa de %.1f °C/min\n", (unsigned long)rs, rt.minBt, rcfg.ror);
          }
        }
      } else if (ok && rt.sp < b + RT_RAMP_LEAD_C) {
        // Rampa: o alvo sobe a RoR constante; se o BT não acompanha, o alvo espera por ele
        rt.sp += rcfg.ror * dt / 60.0f;
      }
      break;

    case PH_COOL:
      rt.sp = NAN;
      cmd.heatOn = false;
      cmd.fanReq = rcfg.fanCool;
      if (ok && b <= rcfg.coolEnd) {
        rtPhase(PH_DONE);
        cmd.fanReq = 0;
        stopRoast("rotina concluída");
        rtAlert("Café pronto! (" + String(b, 0) + " °C)");
      }
      break;

    default:
      break;
  }
}

// Parâmetros da rotina vindos da página (só os presentes); nullptr = ok
static const char *parseRoutineCfg(RoutineCfg &c) {
  static char err[80];
  auto num = [](const char *k, float &v) { if (server.hasArg(k)) v = server.arg(k).toFloat(); };
  auto pct = [](const char *k, uint8_t &v) { if (server.hasArg(k)) v = constrain(server.arg(k).toInt(), 0, 100); };
  num("preheat", c.preheat); num("ror", c.ror); num("final", c.final_); num("cool", c.coolEnd); num("drop", c.drop);
  pct("fan", c.fan); pct("fan_cool", c.fanCool);
  float tmax = BT_MAX_C - 10;
  if (!(c.preheat >= 50 && c.preheat <= tmax)) snprintf(err, sizeof err, "Pré-aquecimento entre 50 e %.0f °C", tmax);
  else if (!(c.ror >= 1 && c.ror <= 30)) snprintf(err, sizeof err, "RoR entre 1 e 30 °C/min");
  else if (!(c.final_ >= 100 && c.final_ <= tmax)) snprintf(err, sizeof err, "Temperatura final entre 100 e %.0f °C", tmax);
  else if (!(c.coolEnd >= 25 && c.coolEnd <= 100)) snprintf(err, sizeof err, "Fim do resfriamento entre 25 e 100 °C");
  else if (!(c.drop >= 3 && c.drop <= 60)) snprintf(err, sizeof err, "Queda da carga entre 3 e 60 °C");
  else if (c.fan < FAN_MIN_PCT_FOR_HEAT) snprintf(err, sizeof err, "Fan da torra precisa ser >= %d %%", FAN_MIN_PCT_FOR_HEAT);
  else if (c.fanCool < COOLDOWN_FAN_PCT) snprintf(err, sizeof err, "Fan do resfriamento precisa ser >= %d %%", COOLDOWN_FAN_PCT);
  else return nullptr;
  return err;
}

// Copia pré-aquecimento / RoR do perfil ativo para a rotina; true se mudou algo
static bool applyProfileToRoutine() {
  bool ch = false;
  if (!isnan(prof.preheat)) { rcfg.preheat = prof.preheat; ch = true; }
  if (!isnan(prof.ror)) { rcfg.ror = prof.ror; ch = true; }
  if (ch) Serial.printf("[ROTINA] parâmetros do perfil %s: pré %.0f °C, RoR %.1f °C/min\n", prof.name.c_str(), rcfg.preheat, rcfg.ror);
  return ch;
}

static void saveRoutineCfg() {
  File f = LittleFS.open("/routine.txt", "w");
  if (!f) return;
  f.printf("preheat=%.1f\nror=%.1f\nfinal=%.1f\ncool=%.1f\ndrop=%.1f\nfan=%u\nfan_cool=%u\n",
           rcfg.preheat, rcfg.ror, rcfg.final_, rcfg.coolEnd, rcfg.drop, rcfg.fan, rcfg.fanCool);
  f.close();
}

static void loadRoutineCfg() {
  File f = LittleFS.open("/routine.txt", "r");
  if (!f) return;
  RoutineCfg c = rcfg;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    int i = l.indexOf('=');
    if (i < 0) continue;
    String k = l.substring(0, i);
    float v = l.substring(i + 1).toFloat();
    if (k == "preheat") c.preheat = v;
    else if (k == "ror") c.ror = v;
    else if (k == "final") c.final_ = v;
    else if (k == "cool") c.coolEnd = v;
    else if (k == "drop") c.drop = v;
    else if (k == "fan") c.fan = constrain((int)v, 0, 100);
    else if (k == "fan_cool") c.fanCool = constrain((int)v, 0, 100);
  }
  // Só aceita se continuar válido com os limites atuais do config.h
  if (c.preheat >= 50 && c.preheat <= BT_MAX_C - 10 && c.ror >= 1 && c.ror <= 30 && c.final_ >= 100 &&
      c.final_ <= BT_MAX_C - 10 && c.coolEnd >= 25 && c.coolEnd <= 100 && c.drop >= 3 && c.drop <= 60 &&
      c.fan >= FAN_MIN_PCT_FOR_HEAT && c.fanCool >= COOLDOWN_FAN_PCT)
    rcfg = c;
}

// =================================================================
// Lógica de segurança e controle
// =================================================================
static void latchFault(const char *msg) {
  faultLatched = true;
  faultMsg = msg;
  cmd.heatOn = false;
  beep(6);
  Serial.printf("[FALHA] %s\n", msg);
}

static void checkOverTemp() {
  if (faultLatched) return;
  char buf[80];
  if (bt.valid() && bt.c > BT_MAX_C) {
    snprintf(buf, sizeof buf, "Sobretemperatura BT: %.1f °C (máx %.0f)", bt.c, BT_MAX_C);
  } else if (et.valid() && et.c > ET_MAX_C) {
    snprintf(buf, sizeof buf, "Sobretemperatura ET: %.1f °C (máx %.0f)", et.c, ET_MAX_C);
  } else {
    return;
  }
  latchFault(buf);
}

#if HW_POPPER
// +24V_MOT presente com o K1 desligado: relé colado ou fiação errada. O K2 e o MOC ficariam
// alimentados sem o firmware pedir, então trava (a resistência continua só no comando do IO10).
static void checkStuckRelay() {
  if (faultLatched || motorPin || !vmotOkSince) { vmotStuckSince = 0; return; }
  if (millis() - motorOffMs < VMOT_COAST_MS) return;   // motor ainda girando por inércia gera tensão
  if (!vmotStuckSince) vmotStuckSince = millis() | 1;
  else if (millis() - vmotStuckSince >= VMOT_STUCK_MS) latchFault("24 V no motor com o relé K1 desligado (relé colado?)");
}
#endif

static bool coolingRequired() {
  if (heaterEverOn && millis() - heaterLastOnMs < COOLDOWN_MIN_MS) return true;
  if (bt.valid() && bt.c > COOLDOWN_TEMP_C) return true;
  if (et.valid() && et.c > COOLDOWN_TEMP_C) return true;
  return false;
}

// Resistência quase no máximo por muito tempo e o BT não sobe: termopar fora do lugar, solto do
// grão ou leitura travada. Só abaixo de HEAT_CHECK_MAX_BT_C (perto do alvo a subida é lenta mesmo).
static void checkHeatResponse(uint32_t now) {
  static uint32_t since = 0;
  static float btStart = 0;
  if (faultLatched || heatOutPct < HEAT_CHECK_MIN_PCT || !bt.valid() || bt.c >= HEAT_CHECK_MAX_BT_C) {
    since = 0;
    return;
  }
  if (!since || bt.c >= btStart + HEAT_CHECK_RISE_C) {
    since = now | 1;
    btStart = bt.c;
  } else if (now - since >= HEAT_CHECK_MS) {
    char buf[96];
    snprintf(buf, sizeof buf, "BT não subiu %.0f °C em %lu s com a resistência a %.0f%% - confira o termopar",
             HEAT_CHECK_RISE_C, (unsigned long)(HEAT_CHECK_MS / 1000), heatOutPct);
    latchFault(buf);
  }
}

// Retorna o motivo que impede o aquecimento (nullptr = liberado).
// *disarm = true quando o motivo deve desarmar a resistência (usuário precisa religar).
static const char *heatBlockReason(bool *disarm) {
  *disarm = true;
  if (faultLatched) return "Falha travada - veja o aviso";
  // Usa o pedido do usuário (não o mínimo forçado pelo resfriamento), senão a resistência
  // poderia ligar "pendurada" na fan de resfriamento que some assim que ela liga.
  if (cmd.fanReq < FAN_MIN_PCT_FOR_HEAT || fanOut < FAN_MIN_PCT_FOR_HEAT)
    return HW_POPPER ? "Ligue o motor para aquecer" : "Fan abaixo do mínimo para aquecer";
#if HW_POPPER
  // Logo depois de ligar o motor o +24V_MOT ainda pode não ter sido lido: só desarma depois da aceleração
  if (!zcOk() && millis() - fanOnSince >= FAN_SPINUP_MS) return "Motor sem 24 V: relé K1, fonte ou fiação";
#else
  if (!zcOk()) return "Sem zero-cross: módulo da fan sem rede/sinal";
#endif
  if (REQUIRE_SENSOR_FOR_HEAT && !bt.valid() && !et.valid()) return "Nenhum termopar válido";
  if (cmd.mode != MODE_MANUAL && !bt.valid()) return "Controle por temperatura precisa do BT";
  if (cmd.mode == MODE_PROFILE) {
    if (prof.n < 2) return "O perfil ativo não tem curva de BT";
    if (!roasting) return "Inicie a torra para seguir o perfil";
    if (profileDone) return "Perfil terminou";
  }
  if (cmd.mode == MODE_ROUTINE && !routineHeating()) return "Inicie a rotina de torra";
  if (millis() - lastClientMs > (routineActive() ? RT_CLIENT_TIMEOUT_MS : CLIENT_TIMEOUT_MS)) return "Página sem comunicação";
  *disarm = false;
  if (millis() - fanOnSince < FAN_SPINUP_MS || !zcOk()) return "Aguardando a fan acelerar";
  return nullptr;
}

static float pidStep(float dtS) {
  float in = bt.c;
  float err = spNow - in;
  pidInteg += PID_KI * err * dtS;
  pidInteg = constrain(pidInteg, 0.0f, 100.0f);
  float d = isnan(pidLastInput) ? 0 : (in - pidLastInput) / dtS;
  pidLastInput = in;
  return constrain(PID_KP * err + pidInteg - PID_KD * d, 0.0f, 100.0f);
}

// Alvo, fan, travas e resistência (não usado no modo só registro)
static void controlOutputs(uint32_t now) {
  // Alvo de temperatura (e fan, no modo perfil)
  spNow = NAN;
  if (cmd.mode == MODE_AUTO) {
    spNow = cmd.setpoint;
  } else if (cmd.mode == MODE_PROFILE && roasting && prof.n >= 2 && !profileDone) {
    float t = (now - roastStartMs) / 1000.0f;
    if (t > prof.pts[prof.n - 1].t) {
      profileDone = true;
      cmd.heatOn = false;
      Serial.println("[TORRA] perfil terminou, resistência desarmada");
    } else {
      spNow = profileAt(t, &cmd.fanReq);
    }
  } else if (cmd.mode == MODE_ROUTINE) {
    spNow = rt.sp;
  }

  // Fan: o pedido, mas com mínimo forçado em falha / resfriamento
  uint8_t fan = cmd.fanReq;
  if (faultLatched) fan = 100;
  else if (coolingRequired() && fan < COOLDOWN_FAN_PCT) fan = COOLDOWN_FAN_PCT;
  if (HW_POPPER && fan) fan = 100;   // motor só liga/desliga
  if (fan != fanOut) setFan(fan);

#if HW_POPPER
  checkStuckRelay();
#endif

  // Travas
  bool disarm;
  blockMsg = heatBlockReason(&disarm);
  if (blockMsg && disarm && cmd.heatOn) {
    cmd.heatOn = false;
    Serial.printf("[TRAVA] resistência desarmada: %s\n", blockMsg);
  }

  // Potência
  static uint32_t lastPid = 0;
  if (!cmd.heatOn || blockMsg) {
    heatOutPct = 0;
    pidInteg = 0;
    pidLastInput = NAN;
    lastPid = now;
  } else if (cmd.mode == MODE_MANUAL) {
    heatOutPct = cmd.powerReq;
  } else if (now - lastPid >= HEATER_WINDOW_MS) {
    heatOutPct = pidStep((now - lastPid) / 1000.0f);
    lastPid = now;
  }

  checkHeatResponse(now);
  if (faultLatched) heatOutPct = 0;

  // PWM lento do SSR / MOC
  uint32_t pos = now % HEATER_WINDOW_MS;
  setHeater(heatOutPct > 0 && pos < heatOutPct * HEATER_WINDOW_MS / 100.0f);
}

static void controlLoop() {
  uint32_t now = millis();

  // Leitura dos termopares a cada 250 ms (conversão do MAX31855 ~100 ms)
  static uint32_t lastRead = 0;
  if (now - lastRead >= (TC_CHIP == 6675 ? 300 : 250)) {
    lastRead = now;
    readThermo(bt);
    if (USE_ET) readThermo(et);
    checkOverTemp();
  }

#if HW_POPPER
  readVmot();
#else
  // Frequência do zero-cross (deve dar ~120 Hz em 60 Hz)
  static uint32_t lastHz = 0, lastZc = 0;
  if (now - lastHz >= 1000) {
    uint32_t c = zcCount;
    zcHz = (c - lastZc) * 1000.0f / (now - lastHz);
    lastZc = c;
    lastHz = now;
  }
#endif

  if (roasting && roastSeconds() >= ROAST_MAX_S) stopRoast("tempo máximo atingido");
  routineStep(now);

  if (LOGGER_ONLY) {
    // Só registro: nada de travas nem saídas, só garante que tudo fica desligado
    cmd.heatOn = false;
    spNow = rt.sp;   // alvo da rotina aparece no gráfico como guia
    blockMsg = nullptr;
    heatOutPct = 0;
    if (fanOut) setFan(0);
    setHeater(false);
  } else {
    controlOutputs(now);
  }
#if HW_POPPER
  motorUpdate();   // depois das saídas: o K1 só abre MOTOR_OFF_DELAY_MS depois do MOC desligar
#endif
  buzzerLoop();

  if (roasting && now - roastLastLogMs >= 1000) {
    roastLastLogMs += 1000;
    logSample();
  }
  ctrlAliveMs = millis();
}

// Vigia da resistência (task do esp_timer, prioridade acima do loop): se o loop ficar preso
// (cliente Wi-Fi lento, gravação na flash...), o PWM lento pararia com o MOC/SSR ligado.
// Aqui só desliga o pino; quando o loop volta, setHeater() retoma o controle normal.
static void onHeaterWatch(void *) {
  if (millis() - ctrlAliveMs > HEATER_STALL_MS) digitalWrite(PIN_HEATER, LOW);
}

// Motivo do reset. Os anormais ficam em resetWhy (aparece na página) e em /resets.txt (últimos 10).
static void checkResetReason() {
  esp_reset_reason_t r = esp_reset_reason();
  const char *why;
  bool bad = true;
  switch (r) {
    case ESP_RST_POWERON: why = "ligada"; bad = false; break;
    case ESP_RST_SW: why = "reinício pelo firmware"; bad = false; break;
    case ESP_RST_EXT: why = "botão de reset"; bad = false; break;
#if ESP_IDF_VERSION_MAJOR >= 5
    case ESP_RST_USB: why = "reset pela USB"; bad = false; break;
#endif
    case ESP_RST_BROWNOUT: why = "queda de tensão (brownout) - alimentação do ESP"; break;
    case ESP_RST_TASK_WDT: why = "watchdog (loop travado)"; break;
    case ESP_RST_INT_WDT: why = "watchdog de interrupção"; break;
    case ESP_RST_WDT: why = "watchdog do chip"; break;
    case ESP_RST_PANIC: why = "erro do firmware (panic)"; break;
    default: why = "desconhecido"; break;
  }
  Serial.printf("Reset: %s (%d)\n", why, (int)r);
  if (!bad) return;
  resetWhy = why;
  String hist;
  File f = LittleFS.open("/resets.txt", "r");
  if (f) { hist = f.readString(); f.close(); }
  hist += why;
  hist += '\n';
  for (;;) {
    int lines = 0;
    for (char c : hist) lines += c == '\n';
    if (lines <= 10) break;
    hist.remove(0, hist.indexOf('\n') + 1);
  }
  f = LittleFS.open("/resets.txt", "w");
  if (f) { f.print(hist); f.close(); }
}

// =================================================================
// Web
// =================================================================
static String jsonStr(const String &s) { return "\"" + s + "\""; }   // nomes já vêm sem " e \ (cleanName)

static String jsonNum(float v, int dec) { return isnan(v) ? String("null") : String(v, dec); }

static void appendTemp(String &s, const char *key, const Thermo &t) {
  s += '"'; s += key; s += "\":";
  s += jsonNum(t.valid() ? t.c : NAN, 2);
  s += ",\""; s += key; s += "_err\":\""; s += thermoFaultStr(t); s += "\",";
}

static const char *modeName(Mode m) {
  return m == MODE_AUTO ? "auto" : m == MODE_PROFILE ? "profile" : m == MODE_ROUTINE ? "routine" : "manual";
}

static void handleState() {
  lastClientMs = millis();
  String s = "{";
  appendTemp(s, "bt", bt);
  appendTemp(s, "et", et);
  s += "\"et_on\":" + String(USE_ET ? "true" : "false");
  s += ",\"fan_req\":" + String(cmd.fanReq);
  s += ",\"fan\":" + String(fanOut);
  s += ",\"zc_hz\":" + String(zcHz, 1);
  s += ",\"motor\":" + String(HW_POPPER ? "true" : "false");   // fan liga/desliga (motor 24 V)
#if HW_POPPER
  s += ",\"vmot\":" + String(vmotV, 1);
#endif
  s += ",\"heat_on\":" + String(cmd.heatOn ? "true" : "false");
  s += ",\"mode\":\"" + String(modeName(cmd.mode)) + "\"";
  s += ",\"power_req\":" + String(cmd.powerReq);
  s += ",\"sp\":" + String(cmd.setpoint, 1);
  s += ",\"sp_now\":" + jsonNum(spNow, 1);
  s += ",\"heat\":" + String(heatOutPct, 1);
  s += ",\"ssr\":" + String(heaterPin ? "true" : "false");
  s += ",\"cooling\":" + String(coolingRequired() ? "true" : "false");
  s += ",\"block\":\"" + String(blockMsg ? blockMsg : "") + "\"";
  s += ",\"fault\":\"" + (faultLatched ? faultMsg : String()) + "\"";
  s += ",\"fan_min\":" + String(FAN_MIN_PCT_FOR_HEAT);
  s += ",\"bt_max\":" + String(BT_MAX_C - 10, 0);
  s += ",\"roasting\":" + String(roasting ? "true" : "false");
  s += ",\"roast_t\":" + String(roastSeconds());
  s += ",\"roast_n\":" + String(roastN);
  s += ",\"roast_id\":" + String(roastId);
  s += ",\"prof_id\":" + jsonStr(prof.id);
  s += ",\"prof_name\":" + jsonStr(prof.name);
  s += ",\"prof_done\":" + String(profileDone ? "true" : "false");
  s += ",\"logger\":" + String(LOGGER_ONLY ? "true" : "false");
  s += ",\"rt\":{\"ph\":\"" + String(phaseName(rt.ph)) + "\"";
  s += ",\"t\":" + String((millis() - rt.phaseMs) / 1000);
  s += ",\"sp\":" + jsonNum(rt.sp, 1);
  s += ",\"tp\":" + String(rt.tp ? "true" : "false");
  s += ",\"tp_t\":" + String(rt.tpS);
  s += ",\"alert\":" + jsonStr(rt.alert);
  s += ",\"aid\":" + String(rt.alertId);
  s += ",\"preheat\":" + String(rcfg.preheat, 1);
  s += ",\"ror\":" + String(rcfg.ror, 1);
  s += ",\"final\":" + String(rcfg.final_, 1);
  s += ",\"cool\":" + String(rcfg.coolEnd, 1);
  s += ",\"drop\":" + String(rcfg.drop, 1);
  s += ",\"fan\":" + String(rcfg.fan);
  s += ",\"fan_cool\":" + String(rcfg.fanCool);
  s += ",\"prof\":" + jsonStr(routineProfileName());
  s += "}";
  s += ",\"reset\":" + jsonStr(resetWhy);
  s += ",\"uptime\":" + String(millis() / 1000);
  s += "}";
  server.send(200, "application/json", s);
}

static void handleCmd() {
  lastClientMs = millis();
  if (LOGGER_ONLY && (server.hasArg("heat") || server.hasArg("fan") || server.hasArg("mode") || server.hasArg("power"))) {
    server.send(409, "text/plain", "Modo só registro (LOGGER_ONLY): fan e resistência desativadas no firmware");
    return;
  }
  if (routineActive() && (server.hasArg("fan") || server.hasArg("mode") || server.hasArg("power") ||
                          server.arg("heat") == "1")) {
    server.send(409, "text/plain", "Rotina em andamento: use os botões da rotina (ou Cancelar)");
    return;
  }
  bool profileRunning = cmd.mode == MODE_PROFILE && roasting;
  if (server.hasArg("fan") && !profileRunning) cmd.fanReq = constrain(server.arg("fan").toInt(), 0, 100);
  if (server.hasArg("power")) cmd.powerReq = constrain(server.arg("power").toInt(), 0, 100);
  if (server.hasArg("sp")) cmd.setpoint = constrain(server.arg("sp").toFloat(), 0.0f, BT_MAX_C - 10);
  if (server.hasArg("mode")) {
    String a = server.arg("mode");
    Mode m = a == "auto" ? MODE_AUTO : a == "profile" ? MODE_PROFILE : MODE_MANUAL;
    if (m != cmd.mode) {
      if (m == MODE_PROFILE && roasting) {
        server.send(409, "text/plain", "Finalize a torra atual antes de mudar para o modo perfil");
        return;
      }
      cmd.mode = m;
      pidInteg = 0;
      pidLastInput = NAN;
    }
  }
  if (server.hasArg("heat")) {
    bool want = server.arg("heat") == "1";
    if (want) {
      bool disarm;
      const char *why = heatBlockReason(&disarm);
      if (why && disarm) {   // recusa armar se alguma trava "dura" estiver ativa
        server.send(409, "text/plain", why);
        return;
      }
    }
    cmd.heatOn = want;
  }
  handleState();
}

static void handleStop() {
  cmd.heatOn = false;
  cmd.powerReq = 0;
  setHeater(false);
  Serial.println("[PARADA] resistência desligada pelo usuário");
  handleState();
}

static void handleReset() {
  bool hot = (bt.valid() && bt.c > BT_MAX_C) || (et.valid() && et.c > ET_MAX_C);
  if (hot) {
    server.send(409, "text/plain", "Ainda acima do limite, aguarde esfriar");
    return;
  }
  faultLatched = false;
  faultMsg = "";
  handleState();
}

static void handleRoastStart() {
  lastClientMs = millis();
  if (roasting) { server.send(409, "text/plain", "Já existe uma torra em andamento"); return; }
  if (routineActive()) { server.send(409, "text/plain", "Rotina em andamento"); return; }
  if (cmd.mode == MODE_PROFILE && prof.n < 2) { server.send(409, "text/plain", "Escolha um perfil com curva de BT antes de iniciar"); return; }
  startRoast();
  handleState();
}

static void handleRoastStop() {
  if (rt.ph == PH_ROAST) rtToCool("Torra finalizada pelo usuário");   // continua registrando o resfriamento
  else stopRoast("finalizada pelo usuário");
  handleState();
}

// POST /api/routine  do=start|cfg|charge|end|abort  (+ parâmetros em start/cfg)
static void handleRoutine() {
  lastClientMs = millis();
  String a = server.arg("do");
  if (a == "start" || a == "cfg") {
    RoutineCfg c = rcfg;
    const char *e = parseRoutineCfg(c);
    if (e) { server.send(400, "text/plain", e); return; }
    rcfg = c;
    saveRoutineCfg();
    if (a == "start" && (e = routineStart())) { server.send(409, "text/plain", e); return; }
  } else if (a == "charge") {
    if (rt.ph != PH_PREHEAT && rt.ph != PH_READY) { server.send(409, "text/plain", "A rotina não está esperando o café"); return; }
    rtCharge();
  } else if (a == "end") {
    if (rt.ph != PH_ROAST) { server.send(409, "text/plain", "Não há torra da rotina em andamento"); return; }
    rtToCool("Torra finalizada pelo usuário");
  } else if (a == "abort") {
    if (routineActive()) rtCancel("Rotina cancelada pelo usuário");
    else rt.ph = PH_OFF;   // "OK" depois do café pronto
  } else {
    server.send(400, "text/plain", "do inválido");
    return;
  }
  handleState();
}

// Registro da torra atual em CSV (from = primeiro índice, para a página buscar só o que falta)
static void handleRoastLog() {
  uint32_t from = server.hasArg("from") ? server.arg("from").toInt() : 0;
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  String chunk = "#id=" + String(roastId) + "\n#profile=" + roastProfile + "\n#from=" + String(from) + "\n";
  for (uint32_t i = from; i < roastN; i++) {
    appendLogRow(chunk, roastLog[i]);
    if (chunk.length() > 2048) {
      server.sendContent(chunk);
      chunk = "";
    }
  }
  server.sendContent(chunk);
  server.sendContent("");
}

static void handleLastRoast() {
  File f = LittleFS.open("/last.csv", "r");
  if (!f) { server.send(404, "text/plain", "Nenhuma torra salva ainda"); return; }
  if (server.hasArg("dl")) server.sendHeader("Content-Disposition", "attachment; filename=ultima-torra.csv");
  server.streamFile(f, "text/csv");
}

static void handleProfiles() {
  String s = "{\"active\":" + jsonStr(prof.id) + ",\"items\":[";
  File dir = LittleFS.open("/p");
  bool first = true;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String fn = f.name();
    if (!fn.endsWith(".csv")) continue;
    String id = fn.substring(0, fn.length() - 4);
    String line = f.readStringUntil('\n');
    String name = line.startsWith("#name=") ? cleanName(line.substring(6)) : id;
    if (!first) s += ',';
    first = false;
    s += "{\"id\":" + jsonStr(id) + ",\"name\":" + jsonStr(name) + "}";
  }
  s += "]}";
  server.send(200, "application/json", s);
}

static void handleProfileGet() {
  String id = server.arg("id");
  File f;
  if (validId(id)) f = LittleFS.open(profPath(id), "r");
  if (!f) { server.send(404, "text/plain", "Perfil não encontrado"); return; }
  server.streamFile(f, "text/plain");
}

static uint32_t countProfiles() {
  uint32_t n = 0;
  File dir = LittleFS.open("/p");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) n++;
  return n;
}

static void handleProfileSave() {
  Profile p;
  String err;
  if (!parseProfile(server.arg("data"), p, err)) { server.send(400, "text/plain", err); return; }
  p.name = cleanName(server.arg("name"));
  if (!p.name.length()) { server.send(400, "text/plain", "Dê um nome ao perfil"); return; }
  p.id = slugify(p.name);
  bool exists = LittleFS.exists(profPath(p.id));
  if (!exists && countProfiles() >= PROFILE_MAX_FILES) {
    server.send(409, "text/plain", "Limite de " + String(PROFILE_MAX_FILES) + " perfis atingido, exclua algum");
    return;
  }
  bool isActive = prof.id.length() && prof.id == p.id;
  if (isActive && roasting && cmd.mode == MODE_PROFILE) {
    server.send(409, "text/plain", "Este perfil está sendo usado na torra atual");
    return;
  }
  File f = LittleFS.open(profPath(p.id), "w");
  if (!f) { server.send(500, "text/plain", "Falha ao gravar na flash"); return; }
  f.print(profileToText(p));
  f.close();
  if (isActive) prof = p;
  server.send(200, "application/json", "{\"id\":" + jsonStr(p.id) + "}");
}

static void handleProfileDelete() {
  String id = server.arg("id");
  if (!validId(id) || !LittleFS.exists(profPath(id))) { server.send(404, "text/plain", "Perfil não encontrado"); return; }
  if (prof.id.length() && prof.id == id) {
    if (roasting && cmd.mode == MODE_PROFILE) {
      server.send(409, "text/plain", "Este perfil está sendo usado na torra atual");
      return;
    }
    prof = Profile();
    LittleFS.remove("/active.txt");
  }
  LittleFS.remove(profPath(id));
  handleProfiles();
}

static void handleProfileUse() {
  String id = server.arg("id");
  if (roasting && cmd.mode == MODE_PROFILE) {
    server.send(409, "text/plain", "Finalize a torra antes de trocar de perfil");
    return;
  }
  Profile p;
  if (!validId(id) || !loadProfileFile(id, p)) { server.send(404, "text/plain", "Perfil não encontrado ou inválido"); return; }
  prof = p;
  File f = LittleFS.open("/active.txt", "w");
  if (f) { f.print(id); f.close(); }
  if (applyProfileToRoutine()) saveRoutineCfg();
  handleState();
}

static bool apOn = false;
static uint32_t wifiLostMs = 0, wifiRetryMs = 0;

static void staBegin() {
  if (strlen(WIFI_EAP_USER)) {
#if CONFIG_ESP_WIFI_ENTERPRISE_SUPPORT
    // WPA2-Enterprise (PEAP/TTLS + MSCHAPv2). Sem certificado da CA: o servidor não é verificado.
    wpa2_auth_method_t method = strcasecmp(WIFI_EAP_METHOD, "TTLS") == 0 ? WPA2_AUTH_TTLS : WPA2_AUTH_PEAP;
    const char *identity = strlen(WIFI_EAP_IDENTITY) ? WIFI_EAP_IDENTITY : WIFI_EAP_USER;
    WiFi.begin(WIFI_SSID, method, identity, WIFI_EAP_USER, WIFI_PASS);
    Serial.printf("Conectando em %s (enterprise %s, usuário %s)\n", WIFI_SSID,
                  method == WPA2_AUTH_TTLS ? "TTLS" : "PEAP", WIFI_EAP_USER);
#else
    Serial.println("[ERRO] este core do ESP32 não suporta WPA2-Enterprise");
#endif
  } else {
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.printf("Conectando em %s\n", WIFI_SSID);
  }
}

static void logStaIp() {
  Serial.printf("Wi-Fi: http://%s  ou  http://%s.local\n", WiFi.localIP().toString().c_str(), HOSTNAME);
}

// Sobe a rede própria. A estação fica parada (sem reconexão automática), porque enquanto ela procura
// a rede o rádio troca de canal e derruba quem está no AP; as novas tentativas ficam com wifiLoop().
static void startAP() {
  WiFi.setAutoReconnect(false);
  if (strlen(WIFI_SSID)) WiFi.disconnect();
  WiFi.mode(strlen(WIFI_SSID) ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  apOn = true;
  wifiRetryMs = millis();
  Serial.printf("AP \"%s\" (senha %s) -> http://%s\n", AP_SSID, AP_PASS, WiFi.softAPIP().toString().c_str());
}

static void stopAP() {
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  apOn = false;
  Serial.println("De volta na rede cadastrada, AP desligado");
  logStaIp();
}

static void setupWifi() {
  WiFi.setHostname(HOSTNAME);
  if (strlen(WIFI_SSID)) {
    WiFi.mode(WIFI_STA);
    staBegin();
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < WIFI_CONNECT_MS) {
      delay(250);
      Serial.print('.');
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) logStaIp();
    else Serial.println("Rede cadastrada não encontrada, subindo o AP");
  }
  if (WiFi.status() != WL_CONNECTED) startAP();
  MDNS.begin(HOSTNAME);   // vale na rede cadastrada e no AP
}

// Chamada a cada volta do loop: sobe o AP se a rede cadastrada sumir e desliga quando ela voltar.
static void wifiLoop() {
  if (!strlen(WIFI_SSID)) return;   // só AP
  uint32_t now = millis();
  bool connected = WiFi.status() == WL_CONNECTED;
  if (!apOn) {
    if (connected) { wifiLostMs = 0; return; }
    if (!wifiLostMs) { wifiLostMs = now; Serial.println("Wi-Fi caiu, tentando reconectar"); }
    if (now - wifiLostMs >= WIFI_LOST_MS) startAP();
    return;
  }
  bool apClients = WiFi.softAPgetStationNum() > 0;
  if (connected) {
    if (!apClients) { wifiLostMs = 0; stopAP(); }   // quem está no AP não perde a página
    return;
  }
  if (!apClients && now - wifiRetryMs >= WIFI_RETRY_MS) {
    wifiRetryMs = now;
    staBegin();
  }
}

// =================================================================
// Gravação pelo Wi-Fi (ArduinoOTA). Só escuta com o torrador parado: a gravação trava o loop
// por vários segundos, então nada pode estar aquecendo, girando ou registrando.
// =================================================================
#if OTA_ENABLED
static bool otaIdle() {
  return !roasting && !routineActive() && !cmd.heatOn && !heaterPin && fanOut == 0 && !coolingRequired()
#if HW_POPPER
         && !motorPin   // o K1 só abre MOTOR_OFF_DELAY_MS depois do MOC
#endif
      ;
}

static void setupOta() {
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.setMdnsEnabled(false);   // o MDNS.begin() já é feito em setupWifi()
  ArduinoOTA.onStart([] {
    cmd.heatOn = false;
    cmd.fanReq = 0;
    setHeater(false);
    setFan(0);
#if HW_POPPER
    writeMotor(false);   // otaIdle() garante que já estava parado
#endif
    LittleFS.end();
    Serial.println("[OTA] gravando firmware novo pelo Wi-Fi");
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static unsigned last = 0;
    unsigned pct = total ? done * 100 / total : 0;
    if (pct / 10 != last / 10) Serial.printf("[OTA] %u%%\n", pct);
    last = pct;
  });
  ArduinoOTA.onEnd([] { Serial.println("[OTA] concluído, reiniciando"); });
  ArduinoOTA.onError([](ota_error_t e) {
    // O LittleFS foi desmontado no onStart: reinicia para voltar ao estado normal
    Serial.printf("[OTA] erro %u, reiniciando\n", (unsigned)e);
    delay(100);
    ESP.restart();
  });
  ArduinoOTA.begin();
  MDNS.enableArduino(3232, true);   // anuncia o serviço OTA (com senha) no mDNS
}

static void otaLoop() {
  if (!otaIdle()) return;
  // A autenticação (PBKDF2-SHA256) leva vários segundos no C3 e a gravação também trava o loop:
  // o watchdog é suspenso só aqui, com tudo desligado (otaIdle)
  esp_task_wdt_delete(NULL);
  ArduinoOTA.handle();
  esp_task_wdt_add(NULL);
}
#endif

static void setupStorage() {
  if (!LittleFS.begin(true)) {   // true = formata na primeira vez
    Serial.println("[ERRO] LittleFS indisponível: perfis e última torra não serão salvos");
    return;
  }
  if (!LittleFS.exists("/p")) LittleFS.mkdir("/p");
  loadRoutineCfg();
  File f = LittleFS.open("/active.txt", "r");
  if (f) {
    String id = f.readString();
    id.trim();
    Profile p;
    if (validId(id) && loadProfileFile(id, p)) {
      prof = p;
      Serial.printf("Perfil ativo: %s\n", prof.name.c_str());
    }
  }
}

// =================================================================
void setup() {
  // Saídas de potência desligadas antes de qualquer outra coisa
  pinMode(PIN_HEATER, OUTPUT);
  digitalWrite(PIN_HEATER, LOW);
#if HW_POPPER
  // Relés do HW-383 ligam em LOW: o nível de "desligado" vai para o registrador antes do pino
  // virar saída, senão o motor dá um pulso no boot
  for (int pin : {PIN_MOTOR, PIN_AUX}) {
    gpio_set_level((gpio_num_t)pin, !RELAY_ON_LEVEL);
    pinMode(pin, OUTPUT);
    digitalWrite(pin, !RELAY_ON_LEVEL);
  }
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  analogSetPinAttenuation(PIN_VMOT, ADC_11db);
#else
  pinMode(PIN_FAN_GATE, OUTPUT);
  digitalWrite(PIN_FAN_GATE, LOW);
#endif

  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Torrador v0.3 ===");
  if (LOGGER_ONLY) Serial.println("MODO SÓ REGISTRO (LOGGER_ONLY): fan e resistência desativadas");

  pinMode(PIN_TC_CS_BT, OUTPUT);
  digitalWrite(PIN_TC_CS_BT, HIGH);
  if (PIN_TC_CS_ET >= 0) {
    pinMode(PIN_TC_CS_ET, OUTPUT);
    digitalWrite(PIN_TC_CS_ET, HIGH);
  }
  pinMode(PIN_TC_SCK, OUTPUT);
  digitalWrite(PIN_TC_SCK, LOW);
  // Pull-up no SO: com o módulo solto a leitura vira 0xFFFF (falha) em vez de 0 °C
  pinMode(PIN_TC_MISO, INPUT_PULLUP);

#if !HW_POPPER
  esp_timer_create_args_t fireArgs = {};
  fireArgs.callback = onFire;
  fireArgs.name = "fan_fire";
  esp_timer_create(&fireArgs, &fireTimer);
  esp_timer_create_args_t offArgs = {};
  offArgs.callback = onGateOff;
  offArgs.name = "fan_gate_off";
  esp_timer_create(&offArgs, &gateOffTimer);

  pinMode(PIN_ZC, INPUT_PULLUP);
  if (!LOGGER_ONLY) attachInterrupt(digitalPinToInterrupt(PIN_ZC), onZeroCross, RISING);
#endif

  setupStorage();
  checkResetReason();

  esp_timer_create_args_t watchArgs = {};
  watchArgs.callback = onHeaterWatch;
  watchArgs.name = "heater_watch";
  esp_timer_handle_t watchTimer;
  esp_timer_create(&watchArgs, &watchTimer);
  ctrlAliveMs = millis();
  esp_timer_start_periodic(watchTimer, 100000);   // 100 ms

  setupWifi();
#if OTA_ENABLED
  setupOta();
#endif

  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html", INDEX_HTML); });
  server.on("/api/state", HTTP_GET, handleState);
  server.on("/api/cmd", HTTP_POST, handleCmd);
  server.on("/api/stop", HTTP_POST, handleStop);
  server.on("/api/reset", HTTP_POST, handleReset);
  server.on("/api/roast/start", HTTP_POST, handleRoastStart);
  server.on("/api/roast/stop", HTTP_POST, handleRoastStop);
  server.on("/api/roast", HTTP_GET, handleRoastLog);
  server.on("/api/routine", HTTP_POST, handleRoutine);
  server.on("/api/last", HTTP_GET, handleLastRoast);
  server.on("/api/profiles", HTTP_GET, handleProfiles);
  server.on("/api/profile", HTTP_GET, handleProfileGet);
  server.on("/api/profile/save", HTTP_POST, handleProfileSave);
  server.on("/api/profile/delete", HTTP_POST, handleProfileDelete);
  server.on("/api/profile/use", HTTP_POST, handleProfileUse);
  server.onNotFound([] { server.send(404, "text/plain", "404"); });
  server.begin();

  // Watchdog: se o loop travar, o chip reinicia e as saídas voltam a LOW
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t wdt = {};
  wdt.timeout_ms = WDT_TIMEOUT_S * 1000;
  wdt.trigger_panic = true;
  if (esp_task_wdt_reconfigure(&wdt) != ESP_OK) esp_task_wdt_init(&wdt);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);
}

void loop() {
  esp_task_wdt_reset();
  controlLoop();
  server.handleClient();
  wifiLoop();
#if OTA_ENABLED
  otaLoop();
#endif

  static uint32_t lastLog = 0;
  if (millis() - lastLog >= 1000) {
    lastLog = millis();
    if (USE_ET) Serial.printf("BT %6.1f  ET %6.1f  ", bt.c, et.c);
    else Serial.printf("BT %6.1f  ", bt.c);
    if (!bt.valid()) Serial.printf("(BT: %s, bruto 0x%08lX)  ", thermoFaultStr(bt), (unsigned long)bt.raw);
    if (routineActive()) Serial.printf("[%s alvo %.1f] ", phaseName(rt.ph), rt.sp);
    if (LOGGER_ONLY) Serial.println(roasting ? "[torra]" : "");
#if HW_POPPER
    else Serial.printf("motor %s  VMOT %4.1f V  heat %5.1f%%  %s%s\n", motorPin ? "ON " : "off", vmotV,
                       heatOutPct, roasting ? "[torra] " : "", blockMsg ? blockMsg : "");
#else
    else Serial.printf("fan %3u%%  ZC %5.1f Hz  heat %5.1f%%  %s%s\n",
                       fanOut, zcHz, heatOutPct, roasting ? "[torra] " : "", blockMsg ? blockMsg : "");
#endif
  }
  delay(1);
}
