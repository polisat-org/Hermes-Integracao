# Plano de testes de bancada: pares de subsistemas

Complementa os testes no PC (`./checks/run_all.sh`, ver README). Aqueles usam o código real de cada lado, mas não
pegam fiação, níveis de tensão, configuração do rádio nem o comportamento dos chips. Este plano testa isso, um par
de cada vez, sempre com o OBC controlado pelo PC.

Ordem sugerida: **0** preparação → **1** cada subsistema sozinho → **2** pares com o OBC (EPS, ADCS, PLD, solo por
cabo) → **3** enlace de rádio → **4** cadeia completa. Cada etapa usa a anterior como referência: se um par falhar,
o defeito está nos dois lados daquele par, não no resto.

---

## 0. Preparação

### 0.1 Controlar o OBC pelo monitor serial

Há duas variantes de firmware que fazem o PC fazer o papel do TT&C, uma para cada placa:

| Placa | Variante | Porta no PC | UARTs |
|---|---|---|---|
| **PCB do OBC** (sem ST-Link) | `--monitor-usb` | USB nativa do STM32 (PA11/PA12), porta COM virtual | iguais ao voo: TT&C USART1, ADCS USART2, PLD USART3 |
| **Nucleo-L476RG** | `--monitor` | USB do ST-Link (USART2), 115200 | ADCS vai para a UART4 (A0/A1), porque a USART2 é o ST-Link |

```bash
cd OBC/functionalCodes/bancadaStateMachine
./stm32/build_flash.sh --monitor-usb --cubeprog    # PCB: grava pelo SWD com o STM32CubeProgrammer
./stm32/build_flash.sh --monitor                   # Nucleo: grava pelo drive NOD_L476RG
# acrescente --local para compilar o que está na sua pasta em vez da main do GitHub
```

**Gravar a PCB.** Ela não tem ST-Link, então precisa de um no conector SWD (SWDIO = PA13, SWCLK = PA14, GND, 3V3 de
referência e, se houver, NRST): um ST-Link avulso (V2/V3) ou o de um Nucleo, tirando os dois jumpers do **CN2** e
ligando o **CN4** (1 VDD alvo, 2 SWCLK, 3 GND, 4 SWDIO, 5 NRST). O `--cubeprog` usa o `STM32_Programmer_CLI` (vem
com o STM32CubeProgrammer); pela interface gráfica dele também dá, gravando `stm32/build/stateMachine.bin` em
`0x08000000`.

**Monitor na PCB.** Ligue o cabo na USB do OBC: o Windows mostra uma nova porta COM (a mesma do `board_obc`). Abra
essa porta no monitor serial (o baud não importa numa porta virtual). No boot o OBC **espera até 15 s** o terminal
abrir antes de imprimir, para não perder as primeiras linhas; depois disso segue sozinho. Se a porta for aberta mais
tarde, as linhas do boot já passaram, mas a linha `tm` repete tudo a cada 10 s. Resetar a placa derruba a porta
COM: feche e abra de novo no monitor (a Arduino IDE reabre sozinha).

A variante USB usa o cristal de 32,768 kHz da placa (LSE) para acertar o clock da USB, como o `board_obc`. Se o
cristal não partir, o OBC roda normalmente, mas sem porta COM.

Nas duas variantes, digite **um caractere hexadecimal** por telecomando. Enter, CR e LF são ignorados, então tanto
faz o "line ending".

| Digite | Bits | Efeito no OBC |
|---|---|---|
| `0` | nenhum | desliga missão, detumbling e apontamento |
| `1` | Mission | liga o payload (manda `A5 5A 01 FE` ao Pi a cada 2 s) |
| `2` | Deploy | deploy da antena (hoje é um stub: só marca `deploy=1`) |
| `4` | Detumbling | ADCS comando 1 |
| `8` | Pointing | ADCS comando 3 (busca de azimute) |
| `5` | Mission + Detumbling | |
| `9` | Mission + Pointing | |
| `c` | Detumbling + Pointing | só detumbling (tem prioridade) |

Regras do `handleTelecommand()` que aparecem nos testes:
- cada comando é o **estado inteiro** desejado: depois de `9`, mandar `8` desliga a missão;
- enquanto a antena não foi aberta, qualquer comando com o bit Deploy (`2`, `3`, `a`, ...) **só** faz o deploy e
  ignora os outros bits. Depois do deploy, o bit é ignorado;
- durante o deploy, todos os comandos são ignorados (`rx ignored: deploy in progress`).

O que muda nas variantes monitor em relação ao voo:
- o debug sai em texto, com uma linha `tm ...` legível a cada telemetria (no voo não há debug);
- a telemetria sai a cada **10 s** (voo: 60 s);
- o ESP32 do TT&C pode continuar ligado na USART1: os comandos dos dois caminhos valem;
- só no Nucleo: ADCS na UART4 (A0/A1) e reset do Nano por fio em D7. Na PCB não há fio de reset: o OBC reinicia o
  Nano só pelo comando 5.

Existe também a variante **bancada** (`./stm32/build_flash.sh` sem opção), com o painel web em
`http://localhost:8780` (`node bridge/server.mjs`). Ela espelha os quadros binários na USART2 e mantém o payload
sempre ligado. Use a variante **monitor** para este plano.

### 0.2 Rodar o teste de um par automaticamente

`bancada/testa_par.mjs` faz os passos da seção 2 sozinho: manda os telecomandos pelo monitor do OBC, confere o que ele
imprime e só para quando precisa de você (soltar um fio, mexer na luz, ler o multímetro). Precisa só do Node.

```bash
node bancada/testa_par.mjs --listar                          # mostra as portas
node bancada/testa_par.mjs adcs --obc COM7                   # WSL: nomes do Windows
node bancada/testa_par.mjs adcs --obc /dev/ttyACM0           # Linux nativo
node bancada/testa_par.mjs ttc  --obc COM7 --solo COM8       # TT&C: também a USB da antena de solo
node bancada/testa_par.mjs pld --sim                         # ensaio do próprio script, sem hardware
```

Pares: `eps`, `adcs`, `pld`, `ttc`. O ambiente é detectado sozinho:
- **WSL:** o WSL não enxerga portas COM, então o script abre cada `COMx` por uma ponte PowerShell (`bancada/relay.ps1`);
- **Linux nativo:** abre `/dev/ttyACM*` / `/dev/ttyUSB*` direto. Sem permissão: `sudo usermod -aG dialout $USER` e entre
  de novo na sessão. A antena de solo (ESP32) pode reiniciar ao abrir a porta no Linux; ela volta em ~1 s.

Se a porta do OBC cair (reset da USB), o script reabre sozinho. No fim imprime APROVADO/REPROVADO, com uma dica em
cada falha, e grava o log completo em `bancada/logs/`.

Gravação do OBC no Linux: `./stm32/build_flash.sh --monitor-usb --stflash` (`sudo apt install stlink-tools`) ou
`--cubeprog` (STM32CubeProgrammer para Linux); sem opção, copia para o drive `NOD_L476RG` montado do Nucleo.

### 0.3 O que o OBC imprime

| Linha | Quando | O que conferir |
|---|---|---|
| `main ready, mode=0 heap_livre=N` | boot | `N` > 0; se aparecer de novo sem você resetar, o OBC reiniciou |
| `eps presentes=0x7F mux=1 mp1=1 ...` | boot | o que respondeu no I2C da EPS (ver P1) |
| `monitor: digite ...` / `monitor USB: digite ...` | boot | a entrada de comandos pelo PC está ativa |
| `rx tc=0x0N` | cada comando | o comando chegou (do TT&C ou do PC) |
| `rx accepted: mission ON` etc. | quando o estado muda | a máquina de estados reagiu |
| `tm 00:01:20 bat1=3900mV/91% ... az=270.5` | a cada 10 s | a telemetria `T` que foi ao TT&C |
| `adcs tx N`, `adcs est det= busca= falha=`, `adcs az=` | ADCS | comando enviado, estado (a cada 2 s), azimute (1/s) |
| `adcs sem resposta`, `adcs reinicia #N` | ADCS mudo | recuperação automática |
| `pld ligar`, `pld bloco N: X avioes ...`, `ttc tx P n=X` | payload | blocos de 4112 B chegando e indo ao TT&C |
| `tcs t=a,b,c,d duty=... valido=1` | a cada bloco do Pi | trailer térmico (temperaturas ×100) |
| `usart1 error=...` | erro na UART do TT&C | não deveria aparecer |

Campos da linha `tm`: `bat1/bat2` = tensão (mV) / carga (%) do MAX17048; `13v8`, `5v` = tensão (V) / corrente (A)
dos barramentos (INA3221); `chg1/chg2` = registradores STATUS/FAULT do MP2733 em hexa; `tbat` = sonda mais fria
do TCS (ou o BME280 se o PLD não mandou nada há 15 s); `test` = BME280; `deploy` 0/1; `az` = último azimute.

### 0.4 Pinos

**PCB do OBC (`--monitor-usb`):** os mesmos sinais do voo. Os conectores estão no esquemático da placa; no MCU:

| Função | MCU | Liga em |
|---|---|---|
| PC (monitor e debug) | PA11/PA12 (USB) | PC, porta COM virtual |
| TT&C | PA9 TX, PA10 RX (USART1, 9600) | ESP32 do satélite GPIO25 (RX) / GPIO26 (TX), ou `wired_ground` GPIO16/GPIO17 |
| ADCS | PA2 TX, PA3 RX (USART2, 9600) | Nano D12 (RX) / D11 (TX) |
| PLD | PB10 TX, PB11 RX (USART3, 115200) | Pi pino 10 (RX) / pino 8 (TX) |
| I2C1 | PB8 SCL, PB9 SDA | BME280, DS3231, MUX da EPS |
| Gravação | PA13 SWDIO, PA14 SWCLK | ST-Link |

Confira no esquemático se a PCB já tem conversão de nível entre o Nano (5 V) e o PA3. Os LEDs da placa (PB5 e os
das UARTs em PC0, PA0, PC2) ficam apagados com o firmware integrado, que não configura esses pinos. O `board_obc`
também deixa PC10–PC12 e PA15 em nível baixo; confirme no esquemático que nenhum deles habilita algo de que o teste
dependa.

**Nucleo-L476RG (`--monitor`):**

| Função | Pino Nucleo | MCU | Liga em |
|---|---|---|---|
| PC (monitor e debug) | USB do ST-Link | USART2 | PC, 115200 |
| TT&C TX | **D8** | PA9 (USART1) | ESP32 do satélite **GPIO25**, ou `wired_ground` **GPIO16** |
| TT&C RX | **D2** | PA10 (USART1) | ESP32 do satélite **GPIO26**, ou `wired_ground` **GPIO17** |
| ADCS TX | **A0** | PA0 (UART4) | Nano **D12** |
| ADCS RX | **A1** | PA1 (UART4) | Nano **D11**, **com divisor** (ver 0.5) |
| ADCS reset | **D7** | PA8 (dreno aberto) | Nano **RST** |
| PLD TX | **D6** | PB10 (USART3) | Pi **pino 10** (GPIO15/RX) |
| PLD RX | CN10 pino 18 | PB11 (USART3) | Pi **pino 8** (GPIO14/TX) |
| I2C SCL | **D15** | PB8 (I2C1) | BME280 (0x76), DS3231 (0x68), MUX da EPS (0x70) |
| I2C SDA | **D14** | PB9 (I2C1) | idem |

Baud: TT&C 9600, ADCS 9600, PLD 115200.

### 0.5 Regras de ligação

- **GND comum** entre todas as placas, sempre. É a causa nº 1 de "não chega nada".
- **TX de um lado no RX do outro.**
- **Níveis lógicos:** Nucleo, ESP32 e Pi são 3,3 V; o **Nano é 5 V**. No sentido Nano D11 → A1 (PA1), use um
  divisor (por exemplo 1 kΩ em série e 2 kΩ para o GND, dá ~3,3 V). No outro sentido (PA0 → D12) os 3,3 V bastam
  para o Nano, mas estão perto do limite: se o Nano perder comandos, use um conversor de nível.
- **I2C:** pull-ups para **3,3 V**, não 5 V. Se a placa da EPS e os módulos BME280/DS3231 têm pull-up cada um, o
  paralelo pode ficar forte demais; com cabos longos, fique em uns 2–4,7 kΩ no total.
- **Rádio E32:** nunca transmitir sem antena (o `cubesat_ttc` liga a 20 dBm). Em bancada, os dois módulos a pelo
  menos 1–2 m um do outro.
- **Roda de reação:** detumbling liga o motor. Para testes só de protocolo, deixe a alimentação do ESCON desligada
  ou a roda presa com segurança.

### 0.6 Material

PCB do OBC com cabo USB e um ST-Link para gravar (ou o Nucleo-L476RG com cabo USB); 2 ESP32 DevKit com E32-433T20D e antenas; Arduino Nano do ADCS (com MPU, LDRs e
ESCON se for testar o controle de verdade); Raspberry Pi com o `hermes-simples`, SDR e antena; placa da EPS com
baterias e fonte; BME280 e DS3231; multímetro; fonte de bancada com leitura de corrente; jumpers; resistores
para o divisor; PC com Node, monitor serial e `arm-none-eabi-gcc`.

### 0.7 Registro

Para cada teste, anote: **ID** (ex. `P2-04`), data, commits gravados (OBC, ADCS, TTC, PLD), resultado
(OK / FALHA / N.A.) e o que foi observado. Salve o log do monitor serial de cada sessão (a maioria dos monitores
tem "salvar em arquivo"; no PuTTY, *Session → Logging*). Modelo no fim deste arquivo.

---

## 1. Cada subsistema sozinho

Só para ter uma referência antes de ligar os pares.

### S-OBC: OBC sozinho, variante monitor

| ID | Passo | Esperado |
|---|---|---|
| S-OBC-01 | Gravar a variante monitor, resetar e abrir o monitor (na PCB, em até 15 s) | `main ready`, `monitor ...: digite ...`, `eps presentes=0x.. ...` (`0x00` se não houver nada da EPS no I2C) |
| S-OBC-02 | Esperar 10 s | linha `tm` a cada 10 s; hora andando se o DS3231 estiver ligado; `test` plausível com o BME280 |
| S-OBC-03 | Digitar `1`, depois `0` | `rx tc=0x01`, `rx accepted: mission ON`, `pld ligar ...`; depois `mission OFF`, `pld desligar` |
| S-OBC-04 | Digitar `3` (Mission + Deploy) | só `rx accepted: deploy`, `deploy task ran`, `deploy done`; a próxima `tm` tem `deploy=1`. Missão **não** liga |
| S-OBC-05 | Digitar `3` de novo | agora `mission ON` (o bit Deploy é ignorado depois do deploy) |
| S-OBC-06 | Digitar `x`, Enter, espaço | nada acontece (só `0`–`9`, `a`–`f` são comandos) |
| S-OBC-07 | Deixar 15 min ligado | nenhum `main ready` novo (o OBC não reiniciou) |

Sem o ADCS ligado, a partir do boot aparecem `adcs sem resposta ...` e, a cada minuto no máximo, `adcs reinicia`.
É o esperado.

### S-ADCS: Nano sozinho

Monitor serial na USB do Nano, 115200. Comandos: `1`/`2` inicia/encerra detumbling, `3`/`4` inicia/encerra
busca de azimute, `?` estado, `L` LDRs, `C` calibra o giroscópio (parado).

| ID | Passo | Esperado |
|---|---|---|
| S-ADCS-01 | Ligar | `# ADCS POLISAT: pinos em estado seguro`, `# MPU WHO_AM_I = 0x71` (ou parecido), bias calibrado |
| S-ADCS-02 | `?` | `# detumbling=0 busca_az=0 giro_ok=1 ...` |
| S-ADCS-03 | `L` com luz de um lado | LDR daquele lado com leitura diferente dos outros |
| S-ADCS-04 | `3`, esperar, `?` | busca ativa; o azimute aponta para a luz; `4` para |

### S-PLD: Raspberry Pi sozinho

| ID | Passo | Esperado |
|---|---|---|
| S-PLD-01 | `systemctl status hermes-simples` | `active (running)` |
| S-PLD-02 | `journalctl -u hermes-simples -f` | um bloco a cada 5 s |
| S-PLD-03 | Com SDR e antena, missão ligada pelo OBC depois (P3) | `/run/dump1090-fa/aircraft.json` com aviões |

Para mexer na UART do Pi sem o OBC: `hermes-simples/teste_uart/console_uart.py` (pare o serviço antes).

### S-SOLO: antena de solo + interface, sem satélite

```bash
cd TTC-Hermes/ground_ui && npm install && npm run build
node bridge/server.mjs --port COM5          # Windows; no Linux /dev/ttyUSB0; no WSL ver README do TTC
# abrir http://localhost:8765
```

| ID | Passo | Esperado |
|---|---|---|
| S-SOLO-01 | Gravar `ground_ttc.ino`, ligar na USB, abrir a interface | ponte conectada, nenhum erro de parser |
| S-SOLO-02 | Mandar um comando pela tela | depois de ~15 s (6 tentativas), confirmação com **falha** (status 1). Mostra que USB e envio funcionam |

---

## 2. Pares com o OBC

Em todos: OBC com a variante monitor, monitor serial aberto, um subsistema ligado por vez.

### P1. OBC ↔ EPS (I2C, MUX PCA9548A)

**Objetivo:** confirmar a leitura de energia que entrou no firmware integrado e que só foi testada com I2C
simulado: endereços, canais do MUX, mapeamento dos barramentos, sinais e escala.

**Ligação:** D15/D14 no I2C da placa da EPS, GND comum, pull-ups em 3,3 V. Atrás do MUX (0x70): canal 0 = MP2733
(0x4B) + MAX17048 (0x36) da bateria 1; canal 1 = idem bateria 2; canal 2 = INA3221 0x40 (tensões); canal 3 =
INA3221 0x41 (correntes). BME280 e DS3231 ficam no barramento principal.

| ID | Passo | Esperado |
|---|---|---|
| P1-01 | Ligar tudo e resetar o OBC | `eps presentes=0x7F mux=1 mp1=1 mp2=1 max1=1 max2=1 ina1=1 ina2=1` |
| P1-02 | Comparar `bat1`/`bat2` com o multímetro nos terminais de cada bateria | diferença ≤ 50 mV; `%` coerente com a tensão |
| P1-03 | Medir os barramentos de 13,8 V e 5 V com o multímetro | `13v8` ≈ 13,8 V e `5v` ≈ 5 V, ±0,1 V. **Se vierem trocados**, trocar `INA3221_CHAN_1`/`CHAN_2` em `eps_ler()` (`OBC/.../Core/Src/eps.c`) |
| P1-04 | Pôr uma carga conhecida em cada barramento (resistor ou carga eletrônica) e comparar com a fonte ou o multímetro em série | corrente com sinal positivo e erro ≤ 10 %. O driver supõe **shunt de 0,1 Ω**: se o da placa for outro, a escala sai errada na mesma proporção |
| P1-05 | Ligar e desligar a fonte de carga | `chg1`/`chg2` (STATUS) muda ao conectar a fonte; FAULT (depois da `/`) em `00` |
| P1-06 | Com a fonte de carga ligada, medir a corrente de carga depois de 2 min e de 10 min | ≤ 1,0 A nas duas leituras. Se subir depois de ~1 min, o watchdog do MP2733 voltou ao padrão e o keepalive não está funcionando |
| P1-07 | Ligar o OBC com a bateria 2 desconectada; conectar depois | boot com `max2=0` e `bat2=0mV`; 1–2 telemetrias depois de conectar, `bat2` aparece |
| P1-08 | Soltar o cabo I2C da EPS com o OBC rodando; recolocar | o OBC não trava; a `tm` continua a cada 10 s, com a hora e o BME280 atualizando e a EPS com o último valor |
| P1-09 | Conferir o resto do I2C com a EPS ligada | a hora do DS3231 anda e o `test` do BME280 continua plausível (o MUX é desligado depois de cada leitura) |

**Aprovado se:** P1-01 a P1-06 e P1-08 OK. Anotar no registro o mapeamento real dos canais do INA e o valor do
shunt.

### P2. OBC ↔ ADCS (UART4 a 9600)

**Objetivo:** comandos 1–5, estado `SDBF!` a cada 2 s, azimute `ddd.d`, recuperação quando o ADCS para de
responder.

**Ligação:** Nucleo: A0 → D12, A1 ← D11 (com divisor), D7 → RST. PCB: PA2 → D12, PA3 ← D11. GND comum. Abra também o monitor da USB do Nano
(outra janela, 115200) para ver o lado dele.

| ID | Passo | Esperado no OBC | Esperado no Nano |
|---|---|---|---|
| P2-01 | Resetar o OBC | `adcs boot do OBC: tx 2 e 4`; em até 5 s, `adcs est det=0 busca=0 falha=0`, repetindo a cada 2 s | `# OBC: comando 2`, `# OBC: comando 4` |
| P2-02 | `4` | `rx accepted: detumbling ON`, `adcs tx 1`; em até 1,5 s, `adcs est det=1` | `# OBC: comando 1` |
| P2-03 | `0` | `detumbling STOP`, `adcs tx 2`, `est det=0` | `# OBC: comando 2` |
| P2-04 | `8` | `pointing ON`, `adcs tx 3`, `est ... busca=1`; depois da busca, `adcs az=ddd.d` 1 vez por segundo; a próxima `tm` tem `az=ddd.d` | `# OBC: comando 3`, `# busca de azimute ATIVA` |
| P2-05 | Mudar a luz de lado | `az` acompanha | |
| P2-06 | `0` | `pointing STOP`, `adcs tx 4`, as linhas `az` param | `# busca de azimute PARADA` |
| P2-07 | `c` | só detumbling (`det=1 busca=0`) | |
| P2-08 | Soltar o fio Nano → OBC (A1 no Nucleo, PA3 na PCB) | depois de 5 s, `adcs sem resposta ... (falha 1/5)`; com 5 falhas, `adcs reinicia #1 ...` (comando 5, mais o pulso no D7 no Nucleo); no máximo 1 reinício por minuto | o Nano reinicia |
| P2-09 | Recolocar o fio | `adcs ok de novo`, `adcs pos-reinicio: reenvia det=.. busca=..` com o último estado pedido | volta ao estado pedido |
| P2-10 | Com `8` ativo, apertar o RESET do Nano | o OBC percebe a divergência (`adcs divergente ...`) e reenvia o comando 3 | busca ativa de novo |
| P2-11 | 10 min em `8` | nenhuma falha; nenhum azimute fora de `000.0`–`359.9` | |

**Aprovado se:** P2-01 a P2-09 OK. Sem o MPU, o Nano recusa o detumbling e o OBC acusa divergência em P2-02.
Isso é o esperado, não é falha do protocolo.

### P3. OBC ↔ PLD (USART3 a 115200)

**Objetivo:** comando LIGAR/DESLIGAR pela UART, blocos de 4112 B a cada 5 s, aviões e trailer térmico até o
quadro do TT&C.

**Ligação:** PB10 (D6 no Nucleo) → pino 10 do Pi, PB11 ← pino 8, GND. Pi com fonte própria; SDR e antena no Pi.

| ID | Passo | Esperado |
|---|---|---|
| P3-01 | Ligar com a missão desligada | `tcs t=... valido=1` a cada 5 s (o Pi manda o trailer mesmo sem missão); nenhum `pld bloco` |
| P3-02 | `1` | `pld ligar (UART cmd 01, repete a cada 2 s)`; no Pi, o serviço liga o SDR; em até ~15 s, `pld bloco N: X avioes ...` e `ttc tx P n=X (Y B)` a cada 5 s, com `Y = 2 + 28·X` |
| P3-03 | Comparar `X` com o `aircraft.json` do Pi | mesma ordem de grandeza (o OBC descarta registros implausíveis; `descartados` deve ser pequeno) |
| P3-04 | Aquecer ou esfriar uma sonda do TCS | o valor correspondente em `tcs t=` muda (×100 °C) e a `tm` usa a sonda mais fria em `tbat` |
| P3-05 | `0` | `pld desligar (UART cmd 00 x3)`; os `pld bloco` param; o `tcs` continua |
| P3-06 | Com a missão ligada, soltar o fio do pino 8 do Pi | depois de 20 s, `pld sem dados ha 20 s`; ao recolocar, `pld resync` e os blocos voltam |
| P3-07 | Reiniciar o Pi com a missão ligada | o OBC continua mandando LIGAR a cada 2 s; o Pi volta a mandar blocos sozinho |
| P3-08 | 30 min com a missão ligada | nenhum `pld erro uart`, nenhum `tcs trailer invalido` |

**Aprovado se:** P3-01, P3-02, P3-05, P3-06 e P3-07 OK.

### P4. OBC ↔ solo por cabo ↔ interface (sem rádio)

**Objetivo:** ver os quadros reais do OBC (`T`, `P`, `H`, `Z`) na interface de solo antes de pôr o rádio no meio.
O `wired_ground.ino` (TTC-Hermes) é uma antena de solo por cabo: fala com o PC igual ao `ground_ttc`.

**Ligação:** PA9 (D8 no Nucleo) → ESP32 **GPIO16**, PA10 (D2) ← ESP32 **GPIO17**, GND. ESP32 na USB do PC (a
interface usa essa porta; o monitor do OBC continua na porta dele).

| ID | Passo | Esperado |
|---|---|---|
| P4-01 | Gravar `wired_ground.ino`, abrir a interface na COM dele, resetar o OBC | telemetria na tela no boot e a cada 10 s, com os mesmos valores da linha `tm` |
| P4-02 | Mandar `9` pela **interface** | confirmação OK na tela; no monitor do OBC, `rx tc=0x09`, `mission ON`, `pointing ON` |
| P4-03 | Com P2 e P3 ligados | aviões e térmico a cada 5 s, azimute 1/s na tela; ICAO e posições batem com o Pi |
| P4-04 | Mandar `0` pelo **monitor** do OBC | o modo muda; a tela mostra o modo pela telemetria seguinte. O "modo comandado" da tela continua o último enviado por ela, porque o OBC não informa o modo atual |

**Aprovado se:** P4-01 a P4-03 OK. Se P4 passa e P5/P6 falham, o problema está no rádio.

---

## 3. Enlace de rádio

### P5. TT&C do satélite ↔ antena de solo (LoRa E32, sem OBC)

**Objetivo:** configuração dos E32 e o RDT (ACK, retransmissão) em rádio de verdade.

**Ligação:** dois ESP32 com E32 (RX 16, TX 17, M0 21, M1 22, AUX 18), antenas nos dois, 1–2 m de distância.
`cubesat_ttc.ino` num, `ground_ttc.ino` no outro (USB do PC, interface aberta).

| ID | Passo | Esperado |
|---|---|---|
| P5-01 | Ligar os dois; mandar um comando pela interface | confirmação **OK** (status 0) em ~0,5–2 s. É o ACK do satélite: prova ida e volta |
| P5-02 | Mandar 20 comandos seguidos | todos OK, nenhum duplicado (opcional: um adaptador USB-serial a 9600 no GPIO26 do satélite mostra cada byte chegando uma vez) |
| P5-03 | Desligar o satélite e mandar um comando | falha (status 1) depois de ~15 s |
| P5-04 | Afastar até começar a falhar (ou atenuar) | anotar a distância/condição em que aparecem retransmissões e falhas |

**Se P5-01 falhar:** confira M0/M1/AUX e, principalmente, se os dois E32 têm o **mesmo endereço, canal e taxa**.
O `configure()` só muda a potência e mantém o resto que estiver gravado no módulo (de fábrica: endereço 0000,
canal 0x17, 2,4 kbps). Um módulo reconfigurado por outro programa para o enlace sem aviso.

### P6. OBC ↔ TT&C do satélite ↔ antena de solo ↔ interface

**Ligação:** como P5, e PA9 (D8) → **GPIO25** e PA10 (D2) ← **GPIO26** do ESP32 do satélite, GND comum.

| ID | Passo | Esperado |
|---|---|---|
| P6-01 | Resetar o OBC | telemetria na tela no boot e a cada 10 s, igual à linha `tm` |
| P6-02 | `9` pela interface, com ADCS e PLD ligados | aviões (`P` de até 562 B, ~4,4 s no ar a 2,4 kbps), térmico e azimute chegando |
| P6-03 | Medir o atraso entre `ttc tx P` no monitor e a chegada na tela | anotar. Estimativa do teste no PC: ~2,5 s de folga a 2,4 kbps com carga de missão (`P` + `H` + 5 `Z` a cada 5 s) |
| P6-04 | Mandar comandos durante a descida de um `P` | o comando chega e é confirmado (o RDT aceita dados enquanto espera ACK) |
| P6-05 | 30 min de missão | nenhuma falha de confirmação; a interface não acumula atraso |

Se P6-05 acumular atraso a 2,4 kbps: subir a taxa dos **dois** E32 (4,8 ou 9,6 kbps) e repetir.

---

## 4. Cadeia completa

Todos ligados: OBC (monitor), EPS, ADCS, PLD, TT&C satélite, antena de solo, interface.

| ID | Passo | Esperado |
|---|---|---|
| C-01 | Boot | `eps presentes=0x7F`; ADCS respondendo; `tcs` a cada 5 s; telemetria na tela |
| C-02 | `2` | `deploy=1` na próxima telemetria |
| C-03 | `4` por 1 min, depois `8` | detumbling e depois azimute; `Z` na tela |
| C-04 | `9` | missão e apontamento juntos; aviões, térmico e azimute na tela |
| C-05 | `0` | tudo para; só a telemetria continua |
| C-06 | 1 h em `9` | nenhum `main ready` novo, nenhum `usart1 error`, nenhum `adcs reinicia`, nenhum `pld sem dados`; bateria e corrente coerentes com a carga |

Depois de C-06, gravar na PCB a variante de voo (`./stm32/build_flash.sh --original --cubeprog`) e repetir C-01 a
C-05 pela interface de solo, já que nessa variante não há monitor nem debug.

---

## 5. Diagnóstico rápido

| Sintoma | Verificar primeiro |
|---|---|
| Nada chega de um subsistema | GND comum; TX↔RX invertidos; baud (TT&C/ADCS 9600, PLD 115200) |
| `rx tc` não aparece ao digitar | porta COM errada; firmware não é a variante monitor (falta `monitor: digite` no boot); outro programa com a porta aberta |
| PCB: nenhuma porta COM nova ao ligar a USB | firmware não é o `--monitor-usb`; cabo só de carga; cristal de 32,768 kHz não partiu |
| PCB: porta aparece mas nada é impresso | terminal aberto depois do boot: espere a próxima linha `tm` (10 s) ou resete e abra em até 15 s |
| `eps presentes=0x00` | MUX sem alimentação, pull-up faltando, SDA/SCL trocados |
| Só um lado da EPS aparece | canal do MUX: bateria 1 = canal 0, bateria 2 = canal 1, INA 0x40 = canal 2, INA 0x41 = canal 3 |
| `adcs sem resposta` com tudo ligado | divisor no D11 → A1; Nano reiniciando (alimentação fraca quando o motor liga) |
| `pld sem dados` com o Pi ligado | serviço parado; fio do pino 8; o Pi ainda subindo o dump1090 (até 15 s) |
| Confirmação com falha em P5 | E32 com configurações diferentes; antena; AUX não ligado |
| Interface ignora quadros | ver o log da ponte; quadro de tamanho diferente = struct mudou de um lado só (rodar `./checks/run_all.sh`) |

---

## Modelo de registro

```text
Data:            Responsável:
Commits:  OBC ______  ADCS ______  TTC ______  PLD ______   Variante OBC: monitor / bancada / voo
ID       Resultado   Observação
P1-01    OK          eps presentes=0x7F
P1-03    FALHA       13v8 mostra 5,02 V e 5v mostra 13,7 V: canais trocados
...
Logs anexados: monitor_OBC_<data>.txt, nano_<data>.txt, ponte_<data>.jsonl
```
