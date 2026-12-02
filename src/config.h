#pragma once

// ================= Wi-Fi =================
// Os valores reais vêm do arquivo .env (lido por scripts/load_env.py na compilação).
// Os abaixo são só os padrões usados quando o .env não existe ou não define a variável.
// WIFI_SSID vazio -> o ESP32 cria a própria rede (modo AP) e a página fica em http://192.168.4.1
// Preenchido -> tenta conectar na rede; se não conseguir (no boot ou se a rede cair depois),
// sobe a própria rede (AP) e continua tentando voltar para a rede cadastrada.
#ifndef WIFI_SSID
#define WIFI_SSID     ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS     ""
#endif
// Rede autenticada (WPA2-Enterprise / 802.1X): WIFI_EAP_USER preenchido ativa o modo enterprise,
// e WIFI_PASS passa a ser a senha do usuário.
#ifndef WIFI_EAP_USER
#define WIFI_EAP_USER     ""
#endif
#ifndef WIFI_EAP_IDENTITY
#define WIFI_EAP_IDENTITY ""      // vazio = igual ao usuário
#endif
#ifndef WIFI_EAP_METHOD
#define WIFI_EAP_METHOD   "PEAP"  // PEAP ou TTLS
#endif
#ifndef AP_SSID
#define AP_SSID       "Torrador"
#endif
#ifndef AP_PASS
#define AP_PASS       "torra1234"      // mínimo 8 caracteres
#endif
#ifndef HOSTNAME
#define HOSTNAME      "torrador"       // http://torrador.local (modo estação)
#endif
#define WIFI_CONNECT_MS   15000   // no boot: tempo tentando a rede cadastrada antes de subir o AP
#define WIFI_LOST_MS      30000   // rede caiu depois do boot: tempo sem conexão até subir o AP
#define WIFI_RETRY_MS     60000   // com o AP no ar: intervalo entre tentativas de voltar para a rede
                                  // (só tenta quando ninguém está conectado no AP)

// ================= Pinos =================
#if CONFIG_IDF_TARGET_ESP32S3
// ESP32-S3 DevKitC-1. Evitados: 0, 3, 45, 46 (strapping), 19/20 (USB), 26-37 (flash/PSRAM)
#define PIN_TC_SCK    12   // SCK dos dois MAX31855 (barramento compartilhado)
#define PIN_TC_MISO   13   // SO  dos dois MAX31855
#define PIN_TC_CS_BT  10   // CS do termopar BT (grão)
#define PIN_TC_CS_ET  9    // CS do termopar ET (ar)
#define PIN_ZC        4    // saída zero-cross do módulo de ângulo de fase
#define PIN_FAN_GATE  5    // entrada de disparo do TRIAC (fan)
#define PIN_HEATER    6    // entrada do SSR da resistência (use pull-down de 10k no hardware!)
#else
// ESP32 clássico (DevKit WROOM-32). Evitados: 6-11 (flash), 0, 2, 5, 12, 15 (strapping),
// 34-39 (só entrada, sem pull-up interno)
#define PIN_TC_SCK    18   // SCK dos dois MAX31855 (barramento compartilhado)
#define PIN_TC_MISO   19   // SO  dos dois MAX31855
#define PIN_TC_CS_BT  21   // CS do termopar BT (grão)
#define PIN_TC_CS_ET  22   // CS do termopar ET (ar)
#define PIN_ZC        27   // saída zero-cross do módulo de ângulo de fase
#define PIN_FAN_GATE  25   // entrada de disparo do TRIAC (fan)
#define PIN_HEATER    26   // entrada do SSR da resistência (use pull-down de 10k no hardware!)
#endif

// ================= Modo só registro =================
// 1 = só lê os termopares e registra/plota a torra. A fan e a resistência ficam SEMPRE desligadas
//     (pinos em LOW, zero-cross ignorado) e a página esconde esses controles.
//     Use enquanto o SSR e o módulo da fan não estiverem instalados (a pipoqueira é ligada por fora).
// 0 = firmware completo, com controle da fan e da resistência.
#ifndef LOGGER_ONLY
#define LOGGER_ONLY   1
#endif

// ================= Rede elétrica / fan (ângulo de fase) =================
#define HALF_CYCLE_US      8333   // 60 Hz -> semiciclo de 8,33 ms
#define ZC_DEBOUNCE_US     4000   // ignora pulsos de zero-cross mais próximos que isso
#define ZC_TIMEOUT_MS      100    // sem zero-cross por esse tempo -> fan considerada parada
#define FAN_MIN_DELAY_US   300    // atraso de disparo em 100 %
#define FAN_MAX_DELAY_US   7800   // atraso de disparo em 1 %
#define GATE_PULSE_US      200    // largura do pulso no gate (carga indutiva pede pulso longo)

// ================= Resistência (SSR, controle proporcional no tempo) =================
#define HEATER_WINDOW_MS   1000   // janela do PWM lento do SSR

// PID (modo automático, controla pelo BT). Unidades: % de potência por °C.
#define PID_KP   5.0f
#define PID_KI   0.05f
#define PID_KD   0.0f

// ================= Torra / perfis =================
#define ROAST_LOG_MAX          3600    // pontos do registro (1 por segundo -> 60 min)
#define ROAST_MAX_S            3600    // torra é encerrada automaticamente após esse tempo
#define ROAST_MIN_SAVE_PTS     30      // torras com menos pontos que isso não sobrescrevem a última salva
#define PROFILE_MAX_PTS        24      // pontos por perfil
#define PROFILE_MAX_FILES      30      // perfis salvos na flash

// ================= Rotina de torra =================
// Pré-aquecimento -> aviso -> carga (queda do BT) -> rampa de RoR -> temperatura final ->
// resfriamento (só fan) -> aviso de café pronto. Os 7 primeiros são só os padrões:
// a página altera e grava em /routine.txt.
#define RT_PREHEAT_C        160.0f  // temperatura do pré-aquecimento (BT)
#define RT_ROR_C_MIN        10.0f   // RoR alvo da torra (°C/min)
#define RT_FINAL_C          210.0f  // BT que encerra a torra e começa o resfriamento
#define RT_COOL_END_C       45.0f   // BT em que o resfriamento termina (café pronto)
#define RT_CHARGE_DROP_C    10.0f   // queda do BT que indica que o café foi colocado
#define RT_FAN_PCT          80      // fan no pré-aquecimento e na torra
#define RT_FAN_COOL_PCT     100     // fan no resfriamento
#define RT_READY_BAND_C     2.0f    // pré-aquecido quando BT >= alvo - isso
#define RT_CHARGE_WINDOW_S  15      // a queda da carga precisa acontecer dentro dessa janela
#define RT_TP_RISE_C        1.5f    // virada: BT subiu isso acima do mínimo depois da carga
#define RT_TP_MIN_S         10      // virada só vale depois desse tempo de torra
#define RT_TP_TIMEOUT_S     180     // sem virada até aqui -> a rampa começa mesmo assim
#define RT_RAMP_LEAD_C      10.0f   // alvo da rampa para de subir se ficar isso à frente do BT
#define RT_PREHEAT_MAX_S    900     // pré-aquecimento que não chega no alvo -> cancela
#define RT_READY_MAX_S      900     // pré-aquecido esperando o café por mais que isso -> cancela
#define RT_CLIENT_TIMEOUT_MS 300000 // durante a rotina: página pode ficar 5 min sem comunicação
                                    // (celular com a tela apagada) antes de desarmar

// ================= Travas de segurança =================
#define FAN_MIN_PCT_FOR_HEAT   40      // fan abaixo disso -> resistência NUNCA liga
#define FAN_SPINUP_MS          2000    // fan precisa estar ligada há esse tempo antes de aquecer
#define BT_MAX_C               250.0f  // sobretemperatura no grão -> desliga e trava
#define ET_MAX_C               290.0f  // sobretemperatura no ar   -> desliga e trava
#define USE_ET                 0
// Chip do termopar: 6675 = MAX6675 (módulo atual) ou 31855 = MAX31855. A pinagem é a mesma.
// Com o chip errado a leitura sai errada (MAX6675 lido como MAX31855 dá o dobro da temperatura).
#ifndef TC_CHIP
#define TC_CHIP                6675
#endif       // 0 = só o termopar do grão (BT); 1 = BT + ET
#define REQUIRE_SENSOR_FOR_HEAT 1      // 1 = exige pelo menos um termopar válido para aquecer
#define TC_FAULT_COUNT         3       // leituras ruins seguidas antes de declarar o termopar com falha
#define CLIENT_TIMEOUT_MS      10000   // página sem comunicação -> resistência desarma
#define COOLDOWN_TEMP_C        60.0f   // acima disso a fan não desliga (resfriamento)
#define COOLDOWN_FAN_PCT       60      // fan mínima durante o resfriamento
#define COOLDOWN_MIN_MS        30000   // após desligar a resistência, fan fica ligada no mínimo esse tempo
#define WDT_TIMEOUT_S          3       // loop travado -> reinicia (saídas voltam a LOW)
