# Torrador de café: firmware do ESP32

Firmware para controlar uma **pipoqueira modificada usada como torrador de café**. Um ESP32 liga o motor
da pipoqueira, controla a resistência, lê a temperatura do grão por termopar e serve uma página web pelo
Wi-Fi para operar o torrador pelo celular ou pelo computador.

A montagem atual é a **placa da pipoqueira com ESP32-C3 SuperMini** ([abaixo](#placa-da-pipoqueira-esp32-c3-supermini)).
O firmware continua suportando a montagem antiga (ESP32 / ESP32-S3 com SSR e módulo de ângulo de fase).


> Leia a seção [Segurança](#segurança) antes de ligar na tomada.

---

## Sumário

- [Hardware](#hardware)
- [Pinagem](#pinagem)
- [Ligações](#ligações)
- [Segurança](#segurança)
- [Como compilar e gravar](#como-compilar-e-gravar)
- [Usando a página](#usando-a-página)
- [Perfis de torra](#perfis-de-torra)
- [Configurações (`config.h`)](#configurações-configh)
- [API HTTP](#api-http)
- [Problemas comuns](#problemas-comuns)
- [Estrutura do projeto](#estrutura-do-projeto)

---

## Hardware

### Placa da pipoqueira (ESP32-C3 SuperMini)

São duas placas, com os mapas de montagem e de conferência em [`scheme/`](scheme):

| Arquivo | Conteúdo |
|---|---|
| [`ligacoes.jpeg`](scheme/ligacoes.jpeg) | O que liga em quê fora das placas (plugue, fonte, caixa, pipoqueira, HW-383). |
| [`pipoqueira-montagem.jpeg`](scheme/pipoqueira-montagem.jpeg) / [`pipoqueira-conferencia.jpeg`](scheme/pipoqueira-conferencia.jpeg) | Placa da pipoqueira (baixa tensão): componentes e pontos para conferir com o multímetro. |
| [`caixa-montagem.jpeg`](scheme/caixa-montagem.jpeg) / [`caixa-conferencia.jpeg`](scheme/caixa-conferencia.jpeg) | Placa da caixa (SELV + rede 127 V): componentes e pontos de conferência. |

| Item | Função |
|---|---|
| ESP32-C3 SuperMini (U4) | Controle e servidor web. Alimentado em 5 V pelo MP1584. |
| HW-550 (MAX6675) + termopar K | Temperatura do grão (BT). Alimentado pelo 3V3 do ESP. |
| HW-383 (relé de 2 canais) | **K1** liga o **motor 24 V** original (fan só liga/desliga). O canal 2 fica de reserva. |
| Fonte S-50-24 + MP1584 | 24 V para o motor e os relés; o MP1584 baixa para 5 V. |
| MOC3043 + BTA41 + K2 (placa da caixa) | Liga a **resistência de 1200 W**. O MOC3043 dispara na passagem por zero. |
| Buzzer ativo (BZ1) | Avisos da rotina e falhas. |

**Intertravamento no hardware:** o LED do MOC3043 e a bobina do K2 (que fecha a fase da resistência) são
alimentados pelo **+24V_MOT**, que só existe com o K1 fechado. Sem o motor, a resistência não tem como ligar,
mesmo que o firmware erre. O +24V_MOT também volta para o ESP por um divisor (IO0) para o firmware confirmar
que o motor está alimentado.

### Montagem antiga (ESP32 / ESP32-S3)

| Item | Função |
|---|---|
| ESP32-S3 DevKitC-1 | Controle e servidor web. O ESP32 clássico (WROOM-32) também é suportado (veja a pinagem). |
| MAX6675 ou MAX31855 (×1 por enquanto, até 2) | Leitura do termopar tipo K. O módulo atual é um **MAX6675** (escolha o chip em `TC_CHIP`). **BT** = grão (instalado), **ET** = ar (opcional, futuro). |
| Termopar tipo K | Sonda de temperatura. |
| SSR (relé de estado sólido) | Liga e desliga a **resistência**. Use um SSR com chaveamento em zero-cross (o comum para cargas resistivas). |
| Módulo de ângulo de fase (dimmer AC com TRIAC + saída zero-cross) | Controla a velocidade da **fan** e informa ao ESP32 a passagem por zero da rede. |
| Disjuntor + fusível | Proteção da entrada da rede. |

---

## Pinagem

O firmware escolhe a pinagem sozinho conforme a placa para a qual foi compilado (`src/config.h`).

### Placa da pipoqueira (ESP32-C3 SuperMini)

| Pino | Sinal | Liga em | O que faz |
|---|---|---|---|
| 5V | +5V | saída do MP1584, VCC do HW-383, buzzer | Alimentação (5,0 V do MP1584). |
| 3V3 | +3V3 | VCC do HW-550 | Alimenta o MAX6675. |
| **IO0** | VMOT_SENSE | divisor 100k/10k do +24V_MOT (C5 100 nF) | ADC: ~2,2 V com o K1 fechado, 0 V aberto. Confirma que o motor está alimentado. |
| **IO1** | K1_IN | IN1 do HW-383 | Motor. **LOW = ligado.** |
| **IO3** | AUX_IN | IN2 do HW-383 | Reserva, mantido desligado (HIGH). |
| **IO5** | SCK | SCK do HW-550 | Clock do MAX6675. |
| **IO6** | TC_CS | CS do HW-550 | Seleção do MAX6675. |
| **IO7** | MISO | SO do HW-550 | Dado do MAX6675. |
| **IO10** | MOC_DRV | R9 → Q3 → LED do MOC3043 | Resistência. **HIGH = ligada** (R10 10k segura em LOW no boot). |
| **IO20** | BUZ_DRV | R16 → Q4 → buzzer | **HIGH = apita.** É o RX da UART0, por isso o serial vai pela USB nativa. |

Livres: IO4 e IO21. IO2, IO8 e IO9 ficaram sem ligação de propósito (strapping; IO8 é o LED azul).

O HW-383 está configurado como **ativo em nível baixo** (`RELAY_ON_LEVEL`). Se o seu módulo tiver o jumper
H/L na outra posição, troque para `HIGH` em `config.h`. No boot o nível de desligado é escrito antes do pino
virar saída, para o motor não dar um pulso.

**Ordem de ligar e desligar** (protege o K2, que nunca abre nem fecha com corrente):

1. Liga: K1 (IO1 em LOW) → +24V_MOT medido no IO0 há 100 ms (`VMOT_SETTLE_MS`, tempo do K2 fechar) e
   motor ligado há 2 s (`FAN_SPINUP_MS`) → só então o MOC (IO10) pode ser acionado.
2. Desliga: MOC em LOW → espera 50 ms (`MOTOR_OFF_DELAY_MS`) → K1 abre.

A resistência é controlada por janela de tempo (1 s, `HEATER_WINDOW_MS`): o MOC3043 só liga e desliga na
passagem por zero, então PWM rápido não funciona.

### ESP32 DevKit (WROOM-32)

| Sinal | GPIO | Liga em | Direção |
|---|---|---|---|
| SCK dos termopares | **18** | `SCK` (ou `CLK`) do MAX31855: os dois módulos no mesmo pino | saída |
| Dados dos termopares | **19** | `SO` (ou `DO`/`MISO`) do MAX31855: os dois módulos no mesmo pino | entrada |
| CS do termopar **BT** (grão) | **21** | `CS` do MAX31855 do grão | saída |
| CS do termopar **ET** (ar) | **22** | `CS` do MAX31855 do ar (só quando `USE_ET = 1`) | saída |
| Zero-cross | **27** | Saída `Z-C` do módulo de ângulo de fase | entrada (pull-up interno) |
| Disparo da fan | **25** | Entrada `PWM`/`GATE` do módulo de ângulo de fase | saída |
| Resistência | **26** | Entrada de controle (`+`) do SSR | saída, **com pull-down de 10 kΩ** |
| 3,3 V | `3V3` | `VCC`/`VIN` dos MAX31855 e alimentação lógica do módulo dimmer (se ele aceitar 3,3 V) | — |
| GND | `GND` | GND de todos os módulos (MAX31855, dimmer, `−` do SSR) | — |

**Pinos que não devem ser usados no ESP32 clássico:**

| GPIO | Motivo |
|---|---|
| 6 a 11 | Ligados à memória flash interna: usar trava a placa. |
| 0, 2, 5, 12, 15 | Pinos de *strapping*: definem o modo de boot e podem impedir a placa de ligar ou gravar. |
| 34 a 39 | Só entrada e sem pull-up interno. |
| 1, 3 | Serial USB (gravação e monitor). |

### ESP32-S3 DevKitC-1 (montagem antiga)

É o ambiente padrão (`esp32-s3-devkitc-1`). Para o ESP32 clássico, selecione `env:esp32dev` no PlatformIO.

| Sinal | GPIO |
|---|---|
| SCK dos termopares | 12 |
| Dados dos termopares (SO) | 13 |
| CS BT | 10 |
| CS ET | 9 |
| Zero-cross | 4 |
| Disparo da fan | 5 |
| Resistência (SSR) | 6 |

---

## Ligações

Para a placa da pipoqueira, veja [`scheme/ligacoes.jpeg`](scheme/ligacoes.jpeg) e os mapas de conferência
(eles trazem o roteiro de teste com o multímetro, sem e com peças, e o primeiro teste com lâmpada).
O diagrama abaixo é da montagem antiga.

```
                 ESP32 DevKit
              ┌──────────────────┐
  MAX31855 BT │ 3V3 ─────────────┼──► VCC  (BT e ET)
  ┌─────────┐ │ GND ─────────────┼──► GND  (todos os módulos)
  │ SCK ────┼─┤ GPIO18           │
  │ SO  ────┼─┤ GPIO19           │
  │ CS  ────┼─┤ GPIO21           │
  └─────────┘ │                  │
  MAX31855 ET │                  │
  (futuro)    │                  │
  SCK/SO nos  │                  │
  mesmos pinos│                  │
  CS ─────────┤ GPIO22           │
              │                  │        Módulo de ângulo de fase (fan)
              │ GPIO27 ◄─────────┼──────  Z-C
              │ GPIO25 ──────────┼──────► PWM / GATE
              │                  │
              │                  │        SSR (resistência)
              │ GPIO26 ──────────┼──┬───► + (controle)
              │                  │  │
              │                  │ [10kΩ] pull-down
              │ GND ─────────────┼──┴───► − (controle)
              └──────────────────┘
```

- **Pull-down de 10 kΩ no pino do SSR (GPIO 26 → GND): obrigatório.** Durante o boot e o reset o pino
  fica flutuando, e sem o resistor o SSR pode ligar a resistência sem a fan.
- **MAX31855 alimentado em 3,3 V.** Muitos módulos aceitam 3–5 V, mas o ESP32 só tolera 3,3 V nos pinos.
- **Termopar tipo K tem polaridade.** Se a temperatura cair quando esquenta, inverta os fios.
- Os dois MAX31855 compartilham `SCK` e `SO`. Só o `CS` é separado.
- Verifique se o seu módulo de ângulo de fase aceita lógica de 3,3 V. Se for só 5 V, use um conversor de nível.
- A parte de **127 V** (SSR, módulo dimmer, pipoqueira) deve ficar isolada fisicamente da parte de baixa tensão.

---

## Segurança

**A resistência NUNCA liga sem a fan.** Sem fluxo de ar, a resistência da pipoqueira queima em segundos.
O firmware só deixa a resistência ligar se **todas** as condições abaixo forem verdadeiras:

| Condição | Padrão |
|---|---|
| Fan pedida e aplicada ≥ mínimo (placa da pipoqueira: motor ligado) | 40 % |
| Sinal de zero-cross chegando (placa da pipoqueira: 24 V no motor medidos no IO0) | ~120 Hz / > 1 V no pino |
| Fan ligada há pelo menos | 2 s |
| Pelo menos um termopar válido | — |
| Sem falha travada (sobretemperatura) | — |
| Página se comunicou recentemente | 10 s |
| (Modos automático/perfil) BT válido | — |
| (Modo perfil) torra em andamento e perfil não terminado | — |

Se alguma trava disparar, a resistência é **desarmada**: ela não volta sozinha, e você precisa religá-la
pela página. A verificação da fan é feita duas vezes: na lógica de controle e em `setHeater()`, que é o
**único** ponto do código que escreve no pino do SSR.

Outras proteções:

- **Sobretemperatura:** BT > 250 °C (ou ET > 290 °C) corta a resistência, põe a fan em 100 % e trava.
  Só sai com "Limpar falha", depois que a temperatura cair.
- **Resfriamento:** depois de aquecer, a fan não desce de 60 % por 30 s, nem enquanto a temperatura estiver
  acima de 60 °C.
- **Watchdog:** se a tarefa de controle travar por 3 s, o ESP32 reinicia e as saídas voltam a desligado.
  A página e o Wi-Fi rodam em outras tarefas: uma conexão lenta não segura o controle nem reinicia o torrador.
- **Termopar solto ou fora do lugar:** leitura zerada do MAX6675 conta como "sem comunicação" (o SO tem
  pull-up). Com a resistência ≥ 80 % por 2 min e o BT abaixo de 150 °C sem subir 5 °C, trava como falha
  (`HEAT_CHECK_*`).
- **O IO0 prova que o K1 fechou, não que o motor gira:** ele mede o +24V_MOT antes do NTC (TH1). Um fio
  do motor solto passa despercebido; o fusível térmico e o bimetal originais continuam indispensáveis.
- **Relé do motor colado** (placa da pipoqueira): 24 V no motor por mais de 1 s com o K1 desligado (fora
  dos 5 s em que o motor ainda gira por inércia) trava como falha.
- **Buzzer** (placa da pipoqueira): 3 bipes a cada aviso da rotina, 6 numa falha.

O software **não substitui** proteções físicas. Mantenha o **fusível térmico original** da pipoqueira.
Na placa da pipoqueira o intertravamento elétrico já existe (MOC e K2 alimentados pelo +24V_MOT). Na
montagem antiga, considere alimentar o SSR da resistência através do circuito da fan: o zero-cross prova
que o módulo da fan tem rede, mas não que o motor está girando. Nas duas, os 24 V / zero-cross provam que
o motor está alimentado, não que está girando.

Nos primeiros testes, troque a resistência por uma **lâmpada incandescente** para ver o SSR funcionando sem risco.

---

## Como compilar e gravar

### 1. Instalar

1. [VS Code](https://code.visualstudio.com/) com a extensão **PlatformIO IDE**.
2. Clone o repositório e abra a pasta no VS Code (**File → Open Folder**).

### 2. Configurar o Wi-Fi (`.env`)

As senhas ficam num arquivo `.env`, que **não vai para o git**. Crie o seu a partir do exemplo:

```bash
cp .env.example .env
```

e edite:

```ini
WIFI_SSID=NomeDaSuaRede
WIFI_PASS=SenhaDaSuaRede
```

| Variável | Para que serve | Padrão |
|---|---|---|
| `WIFI_SSID` / `WIFI_PASS` | Rede onde o torrador se conecta. **Vazio = o ESP32 cria a própria rede.** | vazio |
| `WIFI_EAP_USER` | Usuário de rede autenticada (WPA2-Enterprise, ex.: eduroam). Preenchido = modo enterprise, e `WIFI_PASS` vira a senha do usuário. | vazio |
| `WIFI_EAP_IDENTITY` | Identidade externa (algumas redes pedem `anonymous@dominio`). | igual ao usuário |
| `WIFI_EAP_METHOD` | `PEAP` ou `TTLS` (fase 2 MSCHAPv2). | `PEAP` |
| `AP_SSID` / `AP_PASS` | Rede criada pelo ESP32 (senha com no mínimo 8 caracteres) | `Torrador` / `torra1234` |
| `HOSTNAME` | Endereço `http://<HOSTNAME>.local` | `torrador` |

Exemplo de rede de universidade (eduroam):

```ini
WIFI_SSID=eduroam
WIFI_EAP_USER=seu.usuario@universidade.br
WIFI_PASS=SuaSenhaDoUsuario
WIFI_EAP_METHOD=PEAP
```

> O certificado do servidor **não é verificado**: uma rede falsa com o mesmo nome poderia capturar a senha.
> Muitas redes de universidade também isolam os aparelhos entre si; nesse caso o celular não acessa o
> ESP32 mesmo estando na mesma rede, e o modo AP é a saída.

Sem `.env` o projeto compila mesmo assim, em modo AP. O arquivo é lido por `scripts/load_env.py` na hora
da compilação, então depois de mudá-lo é só gravar de novo.

### 3. Gravar

1. Conecte o ESP32 no USB.
2. Na barra inferior do VS Code, confira se o ambiente é **`env:esp32-c3-supermini`** (o padrão). Para a montagem antiga: `env:esp32-s3-devkitc-1` ou `env:esp32dev`.
3. Clique em **→ Upload**.
4. Clique em **🔌 Serial Monitor** (115200) para ver o IP e o log.

Pela linha de comando:

```bash
pio run -e esp32-c3-supermini -t upload
pio device monitor
```

> A **primeira** compilação baixa o toolchain do ESP32 e pode levar vários minutos.

#### Gravar pelo Wi-Fi (OTA), placa da pipoqueira

Depois que a placa estiver montada no torrador, dá para gravar sem o cabo:

```bash
pio run -e esp32-c3-supermini-ota -t upload
```

- O computador precisa estar na mesma rede que o torrador (ou conectado no AP `Torrador`; aí troque
  `upload_port` para `192.168.4.1`). Se o `torrador.local` não resolver, use o IP:
  `pio run -e esp32-c3-supermini-ota -t upload --upload-port 10.x.x.x`.
- A senha é `OTA_PASS` do `.env` (padrão `torra1234`); o firmware e o upload usam a mesma automaticamente.
- **Só grava com o torrador parado:** sem torra, sem rotina, resistência desarmada, motor desligado e
  fora do resfriamento. Fora disso o ESP nem responde (`No response from the ESP`).
- A tabela de partições com OTA (`partitions_ota.csv`) só entra numa gravação **pelo USB**
  (`env:esp32-c3-supermini`). Trocar a tabela apaga o LittleFS (perfis e última torra).
- Depois de gravar, a placa reinicia sozinha (~15 s até voltar para a rede).

### 4. Abrir a página

O monitor serial mostra o endereço logo no boot:

```
=== Torrador v0.4 ===
Conectando em MinhaRede
........
Wi-Fi: http://192.168.15.4  ou  http://torrador.local  (sinal -55 dBm)
```

- **Com Wi-Fi configurado:** abra o IP mostrado (ou `http://torrador.local`) num aparelho **na mesma rede**.
- **Modo AP:** conecte na rede `Torrador` (senha `torra1234`) e abra `http://192.168.4.1`.

**Se a rede cadastrada não aparecer**, o ESP32 sobe a rede `Torrador` sozinho:

- no boot, depois de 15 s tentando conectar (`WIFI_CONNECT_MS`);
- se a rede cair depois, após 30 s sem conexão (`WIFI_LOST_MS`). A torra continua normalmente: é só
  passar o celular para a rede `Torrador` e abrir `http://192.168.4.1`.

Com o AP no ar, ele tenta voltar para a rede cadastrada a cada 1 min (`WIFI_RETRY_MS`), mas **só quando
ninguém está conectado no AP**, porque durante a tentativa o rádio troca de canal e derrubaria o celular.
Quando consegue, desliga o AP e volta para o IP de sempre.

Digite sempre com **`http://`**: o ESP32 não tem https.

---

## Usando a página

| Quadro | O que faz |
|---|---|
| **BT / ET** | Temperaturas atuais. Mostra o erro do termopar quando houver (aberto, curto, sem comunicação). |
| **Torra** | Cronômetro e botão **Iniciar / Finalizar torra**. Funciona em qualquer modo. |
| **Rotina de torra** | Torra automática do pré-aquecimento até o café pronto (veja abaixo). |
| **RoR** | *Rate of rise* do BT em °C/min, embaixo da temperatura e no gráfico (curva verde, eixo direito). A janela do cálculo (1, 15 ou 30 s) é escolhida acima do gráfico: 1 s é a diferença entre as duas últimas leituras, bem ruidosa. |
| **Gráfico** | Aba **Torra**: torra atual (BT, alvo, potência da resistência) com a última torra e o perfil por cima. Aba **Ao vivo**: últimos 10 min. |
| **Fan** / **Motor** | Montagem antiga: velocidade da fan e frequência do zero-cross (cerca de 120 Hz). Placa da pipoqueira: botão liga/desliga do motor e a tensão medida no motor (cerca de 24 V ligado). |
| **Resistência** | Liga/desliga e modo de controle. O aviso amarelo 🔒 diz qual trava está impedindo o aquecimento. |
| **Perfis** | Criar, editar, salvar, excluir e ativar perfis. |
| **Última torra salva** | Resumo e download em CSV. |
| **PARAR AQUECIMENTO** | Desliga a resistência na hora. A fan continua ligada para resfriar. |

### Modo só registro (`LOGGER_ONLY`)

Enquanto o SSR e o módulo da fan não estão instalados, o firmware pode ser usado só para registrar e
plotar a temperatura: ligue a pipoqueira pelo botão dela e use **Iniciar / Finalizar torra** normalmente.
Com `LOGGER_ONLY = 1` (o padrão agora é `0`, firmware completo):

- os pinos da fan e do SSR ficam sempre em LOW e o zero-cross é ignorado;
- a página mostra o selo **só registro** e esconde os quadros Fan, Resistência e o botão de parada;
- `/api/cmd` recusa `fan`, `heat`, `mode` e `power` (409);
- o registro grava `heat` e `fan` como 0;
- um perfil ativo aparece no gráfico como curva de referência.

Quando instalar a fan e a resistência, mude para `LOGGER_ONLY = 0` e grave de novo.

### Rotina de torra

O quadro **Rotina de torra** faz a torra inteira sozinho, em fases:

| Fase | O que acontece | Passa para a próxima quando |
|---|---|---|
| **Pré-aquecimento** | Fan (motor) ligada e resistência a 100 % até o BT chegar perto da temperatura de pré-aquecimento (padrão 120 °C; vazia e tampada a pipoqueira estabiliza em ~130 °C). | BT chega a 2 °C do alvo → **aviso "pode colocar o café"**. |
| **Coloque o café** | O PID segura a temperatura de pré-aquecimento (partindo de 80 % de potência, `RT_HOLD_INIT_PCT`) e espera. | O BT cai de repente (queda configurável, padrão 10 °C em até 15 s) = café colocado. Também dá para apertar **Café colocado**. |
| **Torra** | **RoR constante, sem tempo de torra.** O cronômetro começa na carga. O alvo do PID começa no BT da carga e sobe exatamente no RoR configurado (padrão 10 °C/min). O alvo nunca fica mais que 10 °C acima do BT (`RT_RAMP_LEAD_C`): na queda da carga ele desce junto e a rampa recomeça de onde o BT estiver, sem tentar recuperar os graus perdidos. Se o BT sobe mais rápido que o RoR, o PID corta a potência. | BT chega na temperatura final → **aviso**. **Finalizar torra** encerra antes. |
| **Resfriamento** | Resistência desligada, fan no máximo do resfriamento. O registro continua. | BT cai até o fim do resfriamento (padrão 45 °C). |
| **Pronto** | Fan desligada e torra salva como última torra → **aviso "café pronto"**. | **OK** volta ao início. |

- Os avisos aparecem numa faixa verde no topo da página, com bipe a cada 4 s por até 1 min (ou até
  apertar **OK**) e vibração no celular. O navegador só libera o som depois de um clique na página:
  o clique em **Iniciar rotina** já serve.
- Os parâmetros ficam em **Parâmetros da rotina** e são gravados na flash (`/routine.txt`). Os padrões
  estão em `config.h` (`RT_*`). Dá para mudar durante a torra; vale na hora.
- Durante a rotina, fan, potência, modo e o botão Iniciar/Finalizar torra ficam bloqueados.
  **PARAR AQUECIMENTO** e **Cancelar rotina** continuam funcionando.
- Pré-aquecimento e RoR também podem vir de um perfil (veja [Perfis de torra](#perfis-de-torra)).
- Durante a rotina, a página pode ficar até **5 min** sem comunicação (celular com a tela apagada) antes de
  desarmar (`RT_CLIENT_TIMEOUT_MS`); fora da rotina continuam 10 s.
- Se uma trava desarmar a resistência (fan, zero-cross, termopar, sobretemperatura, página sem comunicação),
  a rotina **não religa sozinha**: durante a torra vai direto para o resfriamento; antes dela, é cancelada.
- Se o RoR não for alcançado (resistência fraca), o alvo para de subir quando fica 10 °C à frente do BT
  (`RT_RAMP_LEAD_C`), para não disparar.
- Por que rampa de temperatura, e não controle direto do RoR medido: o RoR medido (inclinação do BT em
  30 s, `RT_ROR_WIN_S`) chega ~15 s atrasado, e a pipoqueira responde em segundos (±2–3 °C/s); o controle
  direto oscilava entre 0 e 100 %. Seguindo a rampa pela temperatura, o RoR fica no alvo: no 1º teste
  com café (03/12/2026) deu 10,3 °C/min de média com alvo 10, BT a ~1 °C da rampa.
- A *virada* (BT parar de cair depois da carga) só é registrada (página e log); não muda o controle.
- **Limite atual:** com o motor a 24 V o fluxo de ar é grande e, com café, a potência chega a ~100 % perto
  de 160 °C. Acima disso o RoR cai. Para torras mais escuras é preciso menos ar (fonte no mínimo, entrada
  de ar parcialmente tampada ou resistor em série com o motor).
- Com `LOGGER_ONLY = 1` a rotina só acompanha: detecta as fases pela temperatura e avisa,
  mas você liga e desliga a pipoqueira. A rampa de RoR aparece no gráfico como alvo, para comparar.

### Modos da resistência

| Modo | Controle |
|---|---|
| **Manual** | Você define a potência (0–100 %). |
| **Automático** | O PID mantém o BT num alvo fixo. |
| **Perfil** | Ao iniciar a torra, o PID segue a curva de BT do perfil e a fan segue a fan do perfil. Quando o perfil acaba, a resistência desarma e a fan continua para resfriar. |

### Registro da torra

- Durante a torra é gravado 1 ponto por segundo: tempo, BT, ET, alvo, potência da resistência e fan (até 60 min).
- Ao **finalizar**, a torra é salva na flash como **última torra** e continua lá depois de desligar.
  Torras com menos de 30 s não substituem a salva.
- O CSV baixado abre no Excel ou no LibreOffice:

```
#profile=Etiópia Clara
#duration=720
t,bt,et,sp,heat,fan
0,24.5,,100.0,0,80
1,25.0,,100.2,35,80
```

> **Mantenha a página aberta e a tela do celular ligada durante a torra.** Se a página ficar 10 s sem se
> comunicar, a resistência desarma por segurança (`CLIENT_TIMEOUT_MS`).

---

## Perfis de torra

Um perfil tem duas partes, as duas opcionais (mas pelo menos uma precisa existir):

- **Parâmetros da rotina**: temperatura de pré-aquecimento e RoR. Ao ativar o perfil
  (**Salvar e usar na torra**), eles são copiados para a **Rotina de torra**, que passa a mostrar
  "parâmetros do perfil …". Campo vazio = o perfil não mexe naquele valor.
- **Curva** para o modo Perfil: uma lista de pontos **tempo → BT alvo + fan**. Entre os pontos, o alvo e a fan variam em linha reta.

1. Em **Perfis**, clique em **Novo** (vem um modelo pronto), em **Abrir** (para editar um salvo) ou em
   **Copiar da última torra** (cria um perfil a partir da última torra, com um ponto por minuto).
2. Ajuste nome e pontos. O tempo é em `min:seg` (ex.: `4:30`). O gráfico mostra a prévia.
3. **Salvar**, ou **Salvar e usar na torra**: já ativa o perfil, aplica pré-aquecimento / RoR na
   rotina e, se o perfil tiver curva, muda para o modo Perfil.
4. Clique em **Iniciar rotina** (rotina de torra) ou em **Iniciar torra** (modo Perfil).

Regras (validadas pelo ESP32 ao salvar):

- curva com 0 ou 2 a 24 pontos, com tempos crescentes, até 60 min (sem curva, o perfil precisa de pré-aquecimento ou RoR);
- pré-aquecimento entre 50 e 240 °C; RoR entre 1 e 30 °C/min;
- BT alvo entre 0 e 240 °C;
- fan **≥ 40 %** (o mínimo para aquecer), para que o perfil nunca desarme a resistência por falta de fan;
- até 30 perfis salvos.

Os perfis ficam na flash do ESP32 (`/p/<id>.csv`), um ponto por linha (`segundos,bt,fan`):

```
#name=Etiópia Clara
#preheat=160.0
#ror=9.5
0,100.0,80
240,150.0,70
600,200.0,60
```

---

## Configurações (`config.h`)

Todos os ajustes ficam em `src/config.h`. Os mais usados:

| Constante | Padrão | Descrição |
|---|---|---|
| `LOGGER_ONLY` | `0` | Modo só registro: só lê o termopar e plota a torra; fan e resistência sempre desligadas. `0` = firmware completo. |
| `USE_ET` | `0` | `1` habilita o segundo termopar (ET, ar). |
| `TC_CHIP` | `6675` | Chip do termopar: `6675` (MAX6675) ou `31855` (MAX31855). Com o chip errado a temperatura sai errada (MAX6675 lido como MAX31855 dá o dobro). |
| `FAN_MIN_PCT_FOR_HEAT` | `40` | Fan mínima para permitir aquecer. Na placa da pipoqueira o motor é liga/desliga: qualquer fan > 0 (inclusive nos perfis e na rotina) liga o motor. |
| `RELAY_ON_LEVEL` | `LOW` | Nível que aciona os relés do HW-383 (placa da pipoqueira). |
| `VMOT_MIN_MV` / `VMOT_SETTLE_MS` | `1000` / `100` | 24 V no motor: tensão mínima no pino do IO0 e tempo presente antes de liberar o MOC. |
| `MOTOR_OFF_DELAY_MS` | `50` | Tempo entre desligar o MOC e abrir o K1. |
| `VMOT_STUCK_MS` / `VMOT_COAST_MS` | `1000` / `5000` | Detecção de relé colado e tempo ignorado enquanto o motor gira por inércia. |
| `FAN_SPINUP_MS` | `2000` | Tempo de aceleração da fan antes de aquecer. |
| `BT_MAX_C` / `ET_MAX_C` | `250` / `290` | Limites de sobretemperatura. |
| `REQUIRE_SENSOR_FOR_HEAT` | `1` | `0` permite aquecer sem termopar (**só para teste, com lâmpada**). |
| `CLIENT_TIMEOUT_MS` | `10000` | Tempo sem comunicação com a página até desarmar. |
| `RT_CLIENT_TIMEOUT_MS` | `300000` | O mesmo, durante a rotina de torra (5 min). |
| `COOLDOWN_TEMP_C` / `COOLDOWN_FAN_PCT` / `COOLDOWN_MIN_MS` | `60` / `60` / `30000` | Resfriamento obrigatório. |
| `PID_KP` / `PID_KI` / `PID_KD` | `3` / `0.1` / `0` | Ganhos do PID (ajustados no 1º teste; anti-windup por integração condicional). |
| `RT_*` | — | Padrões e tempos da rotina de torra (pré-aquecimento, RoR, temperatura final, detecção da carga e da virada, limites de espera, `RT_RAMP_LEAD_C`, `RT_HOLD_INIT_PCT`). |
| `HEAT_CHECK_*` | `80` / `120000` / `5` / `100` | Falha se a resistência fica ≥ 80 % por 2 min sem o BT subir 5 °C acima do menor valor (só com BT < 100 °C: acima disso a pipoqueira pode estabilizar de verdade). |
| `COOLDOWN_HYST_C` / `COOLDOWN_END_MS` | `10` / `5000` | O resfriamento começa acima de 60 °C e só termina abaixo de 50 °C por 5 s (sem o motor ficar ligando e desligando). |
| `HEATER_WINDOW_MS` | `1000` | Janela do PWM lento da resistência (SSR ou MOC3043). |
| `ZC_DEBOUNCE_US` | `4000` | Filtro do zero-cross. Ajuste se o ZC marcar muito diferente de 120 Hz. |
| `GATE_PULSE_US` | `200` | Largura do pulso no TRIAC. Aumente se a fan oscilar. |
| `FAN_MIN_DELAY_US` / `FAN_MAX_DELAY_US` | `300` / `7800` | Atraso de disparo em 100 % e em 1 %. |

---

## API HTTP

A página usa esta API, que também serve para scripts ou outros clientes. Os `POST` recebem parâmetros de formulário.

| Método | Rota | Parâmetros | Descrição |
|---|---|---|---|
| GET | `/api/state` | — | Estado completo (JSON). Na placa da pipoqueira: `motor: true` e `vmot` (tensão do motor em V). |
| POST | `/api/cmd` | `fan`, `heat` (0/1), `mode` (`manual`/`auto`/`profile`), `power`, `sp` | Comandos. Todos opcionais. |
| POST | `/api/stop` | — | Desliga a resistência. |
| POST | `/api/reset` | — | Limpa a falha de sobretemperatura. |
| POST | `/api/roast/start` | — | Inicia a torra. |
| POST | `/api/roast/stop` | — | Finaliza e salva a torra. |
| POST | `/api/routine` | `do` (`start`/`cfg`/`charge`/`end`/`abort`); em `start`/`cfg`: `preheat`, `ror`, `final`, `cool`, `drop`, `fan`, `fan_cool` | Rotina de torra: iniciar, salvar parâmetros, marcar a carga, encerrar a torra (vai para o resfriamento), cancelar / OK. |
| GET | `/api/roast` | `from` | Registro da torra atual (CSV) a partir do ponto `from`, em blocos de até 400 pontos (`#more=1` = ainda tem mais). |
| GET | `/api/last` | `dl` | Última torra salva (CSV). `dl=1` baixa como arquivo. |
| GET | `/api/profiles` | — | Lista de perfis (JSON). |
| GET | `/api/profile` | `id` | Conteúdo do perfil. |
| POST | `/api/profile/save` | `name`, `data` | Salva o perfil (`data` = linhas `segundos,bt,fan`). |
| POST | `/api/profile/delete` | `id` | Exclui o perfil. |
| POST | `/api/profile/use` | `id` | Ativa o perfil para o modo Perfil. |

Exemplo:

```bash
curl http://torrador.local/api/state
curl -X POST http://torrador.local/api/cmd -d fan=60
```

---

## Problemas comuns

| Sintoma | Causa / solução |
|---|---|
| `This chip is ESP32, not ESP32-S3` ao gravar | Ambiente errado: selecione `env:esp32dev` na barra inferior do VS Code. |
| Gravação parada em `Connecting....___` | Segure o botão **BOOT** da placa até começar a gravar. |
| Página carregando para sempre | Use o endereço mostrado no monitor serial, com `http://`, e com o aparelho na mesma rede. O `192.168.4.1` só vale no modo AP. |
| Termopar "sem comunicação" | Confira as ligações de SCK/SO/CS, o VCC em 3,3 V e o GND. |
| Termopar "aberto" | O termopar está desconectado do MAX31855. |
| "Motor sem 24 V" | O K1 fechou mas o IO0 não viu tensão: confira o relé, a fonte, o J8 e o divisor R14/R15. Se o motor nem tenta ligar, confira o jumper H/L do HW-383 (`RELAY_ON_LEVEL`). |
| "Relé colado" | Tem 24 V no motor com o K1 desligado. Confira o K1 e se o NA está mesmo no J8.2. |
| Serial mudo na SuperMini | O serial é pela USB nativa (`ARDUINO_USB_CDC_ON_BOOT`). Desconecte e reconecte o USB depois de gravar. |
| ZC em 0 Hz / "Sem zero-cross" | O módulo da fan está sem rede ou o pino Z-C não está no GPIO 27. Sem isso a resistência não liga (é proposital). |
| Fan oscilando | Ajuste `GATE_PULSE_US` (aumentar) e `ZC_DEBOUNCE_US`. |
| Resistência desarma sozinha | Leia o aviso 🔒 na página ou o log serial (`[TRAVA] ...`). |
| Página lenta ou caindo | Veja o sinal no serial (`sinal -70 dBm`) ou no campo `rssi` do `/api/state`. Pior que ~-75 dBm: aproxime do roteador. Na rede própria, o `ap_rssi` do `/api/state` mostra o sinal do aparelho visto pela placa. `WIFI_TX_POWER` (`config.h`) em 15 dBm foi o que funcionou nesta placa; 8,5 dBm é fraco demais e 19,5 dBm caiu durante o aquecimento. Prefira o IP ao `.local`, que é lento em alguns celulares. |
| `.env não encontrado` na compilação | Crie o `.env` a partir do `.env.example`. Sem ele, o ESP32 sobe em modo AP. |

---

## Estrutura do projeto

```
├── platformio.ini       # placas, partição da flash e script do .env
├── partitions_ota.csv   # partições da placa da pipoqueira (com OTA)
├── scheme/              # mapas da placa da pipoqueira e da caixa, ligações, pinos (info.txt)
├── .env.example         # modelo de configuração do Wi-Fi (copie para .env)
├── scripts/
│   ├── load_env.py      # lê o .env e passa para o firmware como #define
│   └── gzip_page.py     # comprime a página (web_page.h) em gzip na compilação
└── src/
    ├── config.h         # pinagem, limites de segurança, PID, ajustes
    ├── main.cpp         # controle, travas, termopares, perfis, torra, servidor web
    └── web_page.h       # página web (HTML/CSS/JS); vai comprimida para o firmware
```

Detalhes de implementação:

- **Motor (placa da pipoqueira):** liga/desliga pelo K1; o IO0 confirma os 24 V e `motorUpdate()` garante a ordem MOC → K1 ao desligar.
- **Fan (montagem antiga):** a interrupção do zero-cross agenda, via `esp_timer`, o disparo do TRIAC com atraso proporcional à velocidade.
- **Tarefas:** o controle (termopares, travas, resistência, motor, registro) roda numa tarefa FreeRTOS própria a cada 5 ms, com prioridade acima do servidor web. A página usa o ESPAsyncWebServer (tarefa `async_tcp`, várias conexões ao mesmo tempo). O `loop()` só cuida do Wi-Fi, do OTA, da gravação da última torra e do serial. O estado compartilhado é protegido por um mutex (`Lock`).
- **Versão do framework:** fixada em `espressif32 @ 6.13.0` (Arduino core 2.0.17) no `platformio.ini`.
- **Wi-Fi:** sem economia de energia (`WiFi.setSleep(false)`), que atrasava cada requisição em 100-300 ms. Potência do rádio em 15 dBm e rede própria no canal 1 (`WIFI_TX_POWER`, `WIFI_AP_CHANNEL`): testado com motor e resistência a 100% sem nenhuma queda; com 8,5 dBm a autenticação falhava e com 19,5 dBm a rede caiu durante o aquecimento. O `/api/state` também informa `chip_c` (temperatura do chip), `ap_rssi` (sinal do aparelho mais fraco na rede própria) e `vmot_mv` (tensão no pino do VMOT). O `/api/state` informa `rssi` (só no modo estação), `heap` e `heap_max` para diagnóstico.
- **Página:** vai para o firmware comprimida em gzip (~10 KB em vez de ~30 KB) e com ETag: com o firmware igual, o navegador reaproveita a página já baixada.
- **Resistência:** PWM lento (janela de 1 s) no SSR ou no MOC3043. A potência é calculada no início de cada janela (um pulso por janela). O PID tem anti-windup (integração condicional), então não passa do alvo depois do pré-aquecimento.
- **Última torra:** gravada aos poucos pelo `loop()` em `/last.tmp` e renomeada para `/last.csv` no fim, sem parar o controle.
- **Armazenamento:** perfis e última torra ficam no LittleFS. Placa da pipoqueira: `partitions_ota.csv` (2 × 1,6 MB de programa para OTA + 640 KB de arquivos). Montagem antiga: `huge_app` (3 MB de programa e ~900 KB de arquivos, sem OTA).
- **OTA:** ArduinoOTA, só atendido com o torrador parado. Durante a gravação, a tarefa de controle mantém tudo desligado e a página recusa comandos.
