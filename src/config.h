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
// Gravação pelo Wi-Fi (ArduinoOTA). Precisa de uma tabela de partições com OTA (partitions_ota.csv).
#ifndef OTA_ENABLED
#define OTA_ENABLED   HW_POPPER
#endif
#ifndef OTA_PASS
#define OTA_PASS      "torra1234"
#endif
#define WIFI_CONNECT_MS   15000   // no boot: tempo tentando a rede cadastrada antes de subir o AP
#define WIFI_LOST_MS      30000   // rede caiu depois do boot: tempo sem conexão até subir o AP
#define WIFI_RETRY_MS     60000   // com o AP no ar: intervalo entre tentativas de voltar para a rede
                                  // (só tenta quando ninguém está conectado no AP)
// Potência do rádio (0 = padrão do ESP32, 19,5 dBm). Testado nesta placa (SuperMini, rede própria):
// 8,5 dBm -> a autenticação falhava a poucos metros; 19,5 dBm -> a rede caiu no meio de um aquecimento;
// 15 dBm -> 0 falhas em ~550 requisições (motor + resistência a 100%, 4 min).
#ifndef WIFI_TX_POWER
#define WIFI_TX_POWER     WIFI_POWER_15dBm
#endif
#define WIFI_AP_CHANNEL   1       // canal da rede própria (1, 6 ou 11; alguns notebooks não enxergam o 11)
#define WIFI_LOOP_MS      250     // intervalo das checagens de rede (AP / reconexão)
#define OTA_LOOP_MS       100     // intervalo entre escutas do OTA (com o torrador parado)

// ================= Tarefas =================
#define CONTROL_PERIOD_MS  5      // período da tarefa de controle (termopar, travas, resistência)
#define CONTROL_TASK_PRIO  5      // acima do servidor web (3, platformio.ini) e do loop() (1)
#define CONTROL_TASK_STACK 6144

// ================= Pinos =================
#if CONFIG_IDF_TARGET_ESP32C3
// Placa da pipoqueira (ESP32-C3 SuperMini), mapas em scheme/. Fan = motor DC 24 V original,
// liga/desliga pelo relé K1 do HW-383. Resistência = MOC3043 (zero-cross) + BTA41, alimentado
// pelo +24V_MOT: no hardware, sem motor não tem como aquecer.
// Evitados: IO2, IO8, IO9 (strapping; IO8 é o LED azul). IO20 é o RX da UART0: serial pela USB nativa.
#define HW_POPPER     1
#define PIN_TC_SCK    5    // SCK do HW-550 (MAX6675)
#define PIN_TC_CS_BT  6    // CS  do HW-550
#define PIN_TC_MISO   7    // SO  do HW-550
#define PIN_TC_CS_ET  -1   // sem termopar ET nesta placa
#define PIN_VMOT      0    // ADC: divisor 100k/10k do +24V_MOT (~2,2 V com o K1 fechado)
#define PIN_MOTOR     1    // IN1 do HW-383 -> relé K1 -> motor
#define PIN_AUX       3    // IN2 do HW-383 (reserva, mantido desligado)
#define PIN_HEATER    10   // R9 -> Q3 -> LED do MOC3043 (HIGH = resistência ligada)
#define PIN_BUZZER    20   // R16 -> Q4 -> buzzer ativo (HIGH = apita)
#define RELAY_ON_LEVEL LOW // HW-383 aciona com nível baixo (confira o jumper H/L do módulo)
#elif CONFIG_IDF_TARGET_ESP32S3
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
#ifndef HW_POPPER
#define HW_POPPER     0    // 0 = fan com ângulo de fase (zero-cross + TRIAC) e SSR
#endif

// ================= Motor 24 V (só HW_POPPER) =================
#define VMOT_DIVIDER       11.0f  // (100k + 10k) / 10k
#define VMOT_READ_MS       50     // intervalo de leitura do ADC (média de 4 amostras)
#define VMOT_MIN_MV        1000   // no pino do ADC: acima disso o +24V_MOT está presente (motor alimentado)
#define VMOT_SETTLE_MS     100    // +24V_MOT presente há esse tempo antes de acionar o MOC (K2 fechar)
#define MOTOR_OFF_DELAY_MS 50     // MOC desligado há esse tempo antes de abrir o K1 (K2 abre sem corrente)
#define VMOT_STUCK_MS      1000   // +24V_MOT presente com o K1 desligado por esse tempo -> relé colado, trava
#define VMOT_COAST_MS      5000   // depois de desligar o K1, ignora a tensão do motor girando por inércia

// ================= Modo só registro =================
// 1 = só lê os termopares e registra/plota a torra. A fan e a resistência ficam SEMPRE desligadas
//     (pinos em LOW, zero-cross ignorado) e a página esconde esses controles.
//     Use enquanto o SSR e o módulo da fan não estiverem instalados (a pipoqueira é ligada por fora).
// 0 = firmware completo, com controle da fan e da resistência.
#ifndef LOGGER_ONLY
#define LOGGER_ONLY   0
#endif

// ================= Rede elétrica / fan (ângulo de fase) =================
#define HALF_CYCLE_US      8333   // 60 Hz -> semiciclo de 8,33 ms
#define ZC_DEBOUNCE_US     4000   // ignora pulsos de zero-cross mais próximos que isso
#define ZC_TIMEOUT_MS      100    // sem zero-cross por esse tempo -> fan considerada parada
#define FAN_MIN_DELAY_US   300    // atraso de disparo em 100 %
#define FAN_MAX_DELAY_US   7800   // atraso de disparo em 1 %
#define GATE_PULSE_US      200    // largura do pulso no gate (carga indutiva pede pulso longo)

// ================= Resistência (SSR / MOC3043, controle proporcional no tempo) =================
// O SSR e o MOC3043 só ligam/desligam na passagem por zero: o controle é por janela de tempo
// (1 s = 120 semiciclos em 60 Hz), nunca PWM rápido.
#define HEATER_WINDOW_MS   1000   // janela do PWM lento da resistência

// PID (modo automático, controla pelo BT). Unidades: % de potência por °C.
#define PID_KP   3.0f   // era 5: oscilava ±5 °C em volta do alvo (ciclo de ~25 s)
#define PID_KI   0.1f   // era 0,05: levava minutos para chegar no alvo
#define PID_KD   0.0f

// ================= Torra / perfis =================
#define ROAST_LOG_MAX          3600    // pontos do registro (1 por segundo -> 60 min)
#define ROAST_LOG_CHUNK        400     // pontos por resposta do /api/roast (~11 KB); a página pede o resto em seguida
#define ROAST_MAX_S            3600    // torra é encerrada automaticamente após esse tempo
#define ROAST_MIN_SAVE_PTS     30      // torras com menos pontos que isso não sobrescrevem a última salva
#define PROFILE_MAX_PTS        24      // pontos por perfil
#define PROFILE_MAX_FILES      30      // perfis salvos na flash

// ================= Rotina de torra =================
// Pré-aquecimento -> aviso -> carga (queda do BT) -> rampa de RoR -> temperatura final ->
// resfriamento (só fan) -> aviso de café pronto. Os 7 primeiros são só os padrões:
// a página altera e grava em /routine.txt.
#define RT_PREHEAT_C        120.0f  // temperatura do pré-aquecimento (BT), com a câmara vazia
                                    // (vazia e tampada ela estabiliza em ~130 °C)
#define RT_ROR_C_MIN        10.0f   // RoR alvo da torra (°C/min), mantido do café colocado até o final
#define RT_ROR_WIN_S        30      // janela da medição do RoR mostrado na página (regressão linear do BT)
#define RT_ROR_MIN_S        10      // RoR só é medido com pelo menos isso de dados
#define RT_RAMP_LEAD_C      10.0f   // alvo da rampa nunca fica mais que isso acima do BT (sem recuperar a queda)
#define RT_FINAL_C          210.0f  // BT que encerra a torra e começa o resfriamento
#define RT_COOL_END_C       45.0f   // BT em que o resfriamento termina (café pronto)
#define RT_CHARGE_DROP_C    10.0f   // queda do BT que indica que o café foi colocado
#define RT_FAN_PCT          80      // fan no pré-aquecimento e na torra
#define RT_FAN_COOL_PCT     100     // fan no resfriamento
#define RT_READY_BAND_C     2.0f    // pré-aquecido quando BT >= alvo - isso (até lá, potência máxima)
#define RT_HOLD_INIT_PCT    80.0f   // potência inicial do PID ao segurar o pré-aquecimento (~a de manutenção)
#define RT_CHARGE_WINDOW_S  15      // a queda da carga precisa acontecer dentro dessa janela
#define RT_TP_RISE_C        1.5f    // virada (só registro): BT subiu isso acima do mínimo depois da carga
#define RT_TP_MIN_S         10      // virada só vale depois desse tempo de torra
#define RT_PREHEAT_MAX_S    900     // pré-aquecimento que não chega no alvo -> cancela
#define RT_READY_MAX_S      900     // pré-aquecido esperando o café por mais que isso -> cancela
#define RT_CLIENT_TIMEOUT_MS 300000 // durante a rotina: página pode ficar 5 min sem comunicação
                                    // (celular com a tela apagada) antes de desarmar

// ================= Travas de segurança =================
#define FAN_MIN_PCT_FOR_HEAT   40      // fan abaixo disso -> resistência NUNCA liga
                                       // (HW_POPPER: o motor é liga/desliga; qualquer fan > 0 = motor ligado)
#define FAN_SPINUP_MS          2000    // fan precisa estar ligada há esse tempo antes de aquecer
#define BT_MAX_C               250.0f  // sobretemperatura no grão -> desliga e trava
#define ET_MAX_C               290.0f  // sobretemperatura no ar   -> desliga e trava
#define USE_ET                 0       // 0 = só o termopar do grão (BT); 1 = BT + ET (não com HW_POPPER)
// Chip do termopar: 6675 = MAX6675 (módulo atual) ou 31855 = MAX31855. A pinagem é a mesma.
// Com o chip errado a leitura sai errada (MAX6675 lido como MAX31855 dá o dobro da temperatura).
#ifndef TC_CHIP
#define TC_CHIP                6675
#endif
#define HEAT_CHECK_MIN_PCT     80      // resistência acima disso...
#define HEAT_CHECK_MS          120000  // ...por esse tempo...
#define HEAT_CHECK_RISE_C      5.0f    // ...sem o BT subir isso -> falha (termopar fora do lugar/travado)
#define HEAT_CHECK_MAX_BT_C    100.0f  // só vale com o BT abaixo disso (acima, a pipoqueira pode estabilizar de verdade)
#define REQUIRE_SENSOR_FOR_HEAT 1      // 1 = exige pelo menos um termopar válido para aquecer
#define TC_FAULT_COUNT         3       // leituras ruins seguidas antes de declarar o termopar com falha
#define TC_MEDIAN_N            5       // mediana das últimas N leituras (1 = sem filtro). Na torra de 04/12
                                       // apareceram picos isolados de 5-20 °C acima de ~125 °C; com 5 leituras
                                       // (1,5 s) descarta até 2 picos seguidos e atrasa só ~0,6 s
#define CLIENT_TIMEOUT_MS      10000   // página sem comunicação -> resistência desarma
#define COOLDOWN_TEMP_C        60.0f   // acima disso a fan não desliga (resfriamento)
#define COOLDOWN_HYST_C        10.0f   // ...e o resfriamento só termina abaixo de 60 - 10 = 50 °C
#define COOLDOWN_END_MS        5000    // ...por esse tempo seguido (ignora o ruído da leitura)
#define COOLDOWN_FAN_PCT       60      // fan mínima durante o resfriamento
#define COOLDOWN_MIN_MS        30000   // após desligar a resistência, fan fica ligada no mínimo esse tempo
// O controle roda numa tarefa própria e é a única vigiada pelo watchdog; a página e o Wi-Fi não
// seguram mais o controle. Os 15 s ficam como margem; quem protege a resistência num travamento
// é o HEATER_STALL_MS (um timer desliga o MOC/SSR se o controle parar de rodar).
#define WDT_TIMEOUT_S          15      // tarefa de controle travada por mais que isso -> reinicia (saídas voltam a LOW)
#define HEATER_STALL_MS        300     // controle sem rodar por esse tempo -> timer desliga a resistência
