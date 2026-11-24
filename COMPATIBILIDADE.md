# Compatibilidade entre OBC, ADCS, TT&C e PLD (Missão Hermes)

Análise de 24/11/2026. O OBC é a referência: cada interface foi conferida contra o que o firmware do OBC envia e espera.
Os itens marcados como **testado** foram verificados com o código real dos dois lados (`checks/run_all.sh`); os outros vêm da leitura do código.

**Resultado: as quatro `main` são compatíveis entre si. 70 verificações, 0 falhas.**

## Versões analisadas (todas na `main`)

| Repo | Commit | O que entrou na `main` em 24/11 |
|---|---|---|
| OBC | `bb9d552` | `adcs_integration` (inclui `payload_integration`) + leitura de EPS na telemetria. Firmware em `functionalCodes/stateMachineInVSCode` |
| ADCS | `5ab23a9` | merge de `protocolo-estado` (estado `SDBF!` e comando 5) |
| TTC-Hermes | `8a36c47` | `integracao-obc` (inclui `comms` e `interface`) + `ground_ui` com os quadros do OBC real |
| PLD-Thermal-Hermes | `5545475` | `integracao-hermes-tcs` (inclui `controle-termico-bateria`): `hermes-simples/` + TCS |

Ficaram fora da `main`, de propósito:
- **OBC `code_state_machine`** (`board_obc`, firmware de teste da PCB): ela reorganiza a raiz do repositório (o `stateMachineInVSCode` vai para `teste_ttc/`). A leitura de EPS dela foi levada para o firmware integrado; a branch continua como referência da placa.
- **TTC-Hermes `testes`**: experimentos de UART de julho, sem relação com a integração.
- A pasta `hermes/` da antiga `main` do PLD (protocolo `AA 55`) continua no repositório, mas o OBC usa o `hermes-simples/`.

## Resumo

| Interface | Meio | Situação |
|---|---|---|
| TT&C → OBC (telecomandos) | USART1, 9600 | ✅ compatível, **testado** (byte 0x00–0x0F, bits Mission/Deploy/Detumbling/Pointing) |
| OBC → TT&C, quadros `T` `P` `H` `Z` | USART1, 9600 | ✅ compatível, **testado** byte a byte |
| TT&C do satélite ↔ **antena de solo** (`cubesat_ttc` × `ground_ttc`) | LoRa E32 + RDT | ✅ compatível, **testado** com os dois sketches reais |
| Antena de solo → **interface de solo** (`ground_ui`) | USB, 115200 | ✅ compatível, **testado** com os quadros reais do OBC, conferindo os valores |
| OBC ↔ ADCS: comandos 1–5, azimute `ddd.d`, estado `SDBF!` | USART2, 9600 | ✅ compatível, **testado** com todos os azimutes de 000.0 a 359.9 |
| PLD → OBC: bloco de 4080 B + trailer TCS de 32 B | USART3, 115200 | ✅ compatível, **testado** (código Python real → C do OBC → TT&C → solo) |
| OBC → PLD: liga/desliga `A5 5A cmd ~cmd` | USART3, 115200 | ✅ compatível (o PLD também aceita os GPIOs) |
| OBC → EPS (MUX PCA9548A, MP2733, MAX17048, INA3221) | I2C1 | ✅ **testado no PC** com barramento I2C simulado; **falta testar na placa** |

## Como cada subsistema entrega os dados

Todas as UARTs são 8N1, sem controle de fluxo. Só o enlace rádio tem CRC e retransmissão; nas UARTs, quem recebe valida pelo tamanho e pelo conteúdo.

| De → para | Meio | O que vai e quando | Como quem recebe confirma |
|---|---|---|---|
| **PLD → OBC** | USART3, 115200 | Bloco cru de 4112 B a cada 5 s: 20 × `Plane_t` de 204 B + trailer TCS de 32 B (magic, versão, CRC) | OBC recebe por DMA o tamanho fixo; descarta aviões vazios/inválidos e confere o CRC do trailer. Sem ACK |
| **OBC → PLD** | USART3, 115200 | `A5 5A 01 FE` (liga) repetido a cada 2 s durante a missão; `A5 5A 00 FF` (desliga) | Pi confere `cmd` × `~cmd`. Sem ACK: a repetição faz o papel de confirmação |
| **ADCS → OBC** | USART2, 9600 | Azimute em texto `ddd.d` (5 B) quando encontra o sol; estado `SDBF!` a cada 2 s e depois de cada comando | OBC valida o formato (`adcs_link.c`); sem `SDBF!` em 5 s conta falha e, após 5, manda o comando 5 |
| **OBC → ADCS** | USART2, 9600 | 1 byte, comandos 1–5, enviado 2× com 20 ms de intervalo (SoftwareSerial do Nano é half-duplex) | Confirmação = próximo `SDBF!` em até 1,5 s |
| **OBC → TT&C** | USART1, 9600 | `'T'`+85 B (1/min), `'P'`+n+28n B e `'H'`+32 B (a cada 5 s, na missão), `'Z'`+5 B (até 1/s, no apontamento) | `ObcFrameParser` do ESP32 valida id, tamanho, `n ≤ 20`, `ddd.d`, `TCS`; quadro parado > 100 ms é descartado. Sem ACK; o OBC não lê o `TTC_BUSY_PIN` |
| **TT&C → OBC** | USART1, 9600 | 1 byte `0x00–0x0F` (bits Mission/Deploy/Detumbling/Pointing), só quando chega um TC válido do solo | OBC aplica a máscara 0x0F |
| **TT&C ↔ antena de solo** | LoRa E32-433T20D, modo transparente | Cada quadro do OBC vira **uma mensagem RDT** sem alteração (fragmentos de 128 B + cabeçalho 12 B + CRC-16). O TC sobe como mensagem RDT de 1 byte | Stop-and-wait: ACK por fragmento, timeout 2,5 s, até 5 retransmissões, bit de sequência descarta duplicatas. Os dois lados aceitam DATA enquanto esperam ACK (TC e TM simultâneos) |
| **Antena de solo → PC** | USB, 115200 | Os quadros do OBC íntegros (`T`/`P`/`H`/`Z`), byte a byte como o OBC mandou, + `'A' cmd status` (3 B) para cada TC (`00` OK, `01` falha no rádio, `02` fila cheia) | `ground_ui/bridge/protocol.mjs` decodifica os 5 tipos; `T` sem CRC é validado por plausibilidade, `H` pelo CRC do TCS |
| **PC → antena de solo** | USB, 115200 | 1 byte por TC; fila de 4. Espera 150 ms de silêncio no rádio (no máximo 2 s) antes de transmitir | Resposta `'A'` acima |

## Antena de solo

`checks/radio_link.cpp` roda o `cubesat_ttc.ino` e o `ground_ttc.ino` **reais**, cada um numa thread, com o E32 simulado (modo de configuração `C1`/`C2`, AUX baixo enquanto transmite, half-duplex e entrega só se endereço, canal e taxa baterem). Resultado:

- Os dois `configure()` deixam endereço `0000`, canal `0x17` e 2,4 kbps (padrão de fábrica) e só mudam a potência para 20 dBm.
- Os quadros reais `T`, `P` (2 e 20 aviões), `H` e `Z` do OBC chegam **idênticos** na USB do PC. O `P` de 562 B leva ~4,4 s a 2,4 kbps.
- Os 16 telecomandos chegam ao OBC uma vez cada, em ordem, com `'A' cmd 00` para o PC.
- TC no meio de um downlink de 562 B: os dois chegam. Fragmento e ACKs perdidos: retransmitidos, sem duplicata.
- Carga de missão (a cada 5 s: `P` de 20 aviões + `H` + 5 `Z`): a 2,4 kbps tudo chega, mas o canal fica ~70 % ocupado e o solo termina ~2,5 s depois do OBC. A 9,6 kbps: ~20 % e ~0,1 s. O tempo de ar é **estimado** (bytes × 8 / taxa + preâmbulo por subpacote de 58 B), então vale como comparação e precisa de confirmação em campo.

Pontos de atenção da antena:
- **Compatibilidade depende da configuração gravada nos módulos.** O `configure()` só ajusta a potência e mantém endereço, canal e taxa que estiverem no E32. Se alguém trocar o canal ou a taxa de um módulo (por um programa de PC, por exemplo), o enlace para em silêncio. Fixar `ADDH/ADDL/CHAN/SPED` no `configure()` dos dois sketches (o `docs/analise_ttc.md` já recomenda canal próprio por causa das outras equipes no 0x17).
- A antena **não traduz nada**: repassa os quadros do OBC. Quem decodifica é o `ground_ui`.

## O que foi corrigido em 24/11

1. **ADCS:** `protocolo-estado` mesclado na `main`. Antes, o OBC ficava em "ADCS sem resposta" e reiniciava o ADCS a cada minuto.
2. **Interface de solo (`ground_ui`):** decodificava o formato antigo (`T` de 79 B, avião de 16 B) e descartava como ruído todos os quadros do OBC. Agora:
   - decodifica `T` (85 B), `P` (28 B por avião), `H` (TCS, com CRC) e `Z`;
   - o simulador gera os mesmos quadros e a mesma cadência do OBC;
   - a tela mostra EPS, TCS, aviões por ICAO e o último telecomando confirmado. A telemetria do OBC não informa o modo.
3. **OBC:** a telemetria levava 0 em todos os campos de EPS. O housekeeping agora lê, como o `board_obc`:
   - o MUX;
   - os 2 carregadores e os 2 medidores de bateria;
   - os 2 INA3221.

   Ele também reaplica os limites do MP2733 a cada 5 s (watchdog do carregador). O firmware compila com `arm-none-eabi-gcc` (63 KB de flash), inclusive a variante de bancada.
4. **Bug no driver INA3221 da equipe:** a escrita de registrador mandava o ponteiro e o valor em duas transações I2C, então nada era gravado. Na PCB isso passava despercebido porque a configuração desejada é igual ao padrão de fábrica (0x7127). Corrigido no firmware integrado; o `board_obc` ainda tem o bug.
5. **PLD:** `integracao-hermes-tcs` levada para a `main`.

## Pendências

- **EPS na placa:** a leitura nova só foi testada no PC. Na PCB, confira:
  - os valores de bateria (mV e %);
  - os barramentos (o mapeamento INA CH1 = 13,8 V e CH2 = 5 V veio do `board_obc`, que diz "ajuste conforme a placa").

  Painéis solares, ADCs do MP2733 e taxa de carga continuam em 0: o `board_obc` também não os lê.
- **Status do carregador:** agora vai o registrador cru (0x0C/0x0D do MP2733). O `board_obc` mandava só 1/0 ("leu ou não").
- **Configuração do E32 não fixada no código:** o `configure()` mantém endereço, canal e taxa gravados no módulo. Fixar os mesmos `ADDH/ADDL/CHAN/SPED` nos dois sketches e sair do canal padrão 0x17.
- **Capacidade do LoRa** (estimada no teste da antena: cabe a 2,4 kbps, com ~70 % de ocupação):
  - enquanto `rdt.sendMessage` bloqueia, os telecomandos esperam;
  - o OBC não lê o `TTC_BUSY_PIN`.

  Sugestões: subir para 4,8 ou 9,6 kbps, ou mandar o `Z` só quando o azimute mudar.
- **Telecomando com Deploy:** com o bit Deploy (antena fechada) o OBC ignora os outros bits do mesmo comando. A interface avisa para mandar o próximo modo depois.
- **Deploy é um stub:** `StartDeployTask` só gera `EVT_DEPLOY_DONE`, sem acionar nada.
- **Payload por GPIO × UART:** o OBC usa só a UART; confirmar se as linhas de GPIO existem na PCB.
- **Detalhes:**
  - o README do ADCS diz `ESCON_READY_CHECK = true`, mas o `config.h` tem `false`;
  - o comentário de `hermes_config.h` fala em 4080 B, mas o DMA recebe 4112 B.

## Diferenças em relação à especificação da equipe (o código está coerente entre os repos)

Os quatro repos concordam entre si nestes pontos. A especificação, porém, diz outra coisa e precisa ser atualizada (ou o código, se a decisão for manter a especificação):

| Especificação | Implementado | Comentário |
|---|---|---|
| Todas as UARTs a 9600 | Payload (USART3) a **115200** | Justificado: 4112 B a 9600 levariam ~4,3 s, quase todo o período de 5 s |
| Payload: `Plane_t` de 4 floats (16 B) | Pi → OBC: **204 B** por avião (45 floats + strings); OBC → TT&C: **28 B** (`PlaneDown_t`: ICAO, lat, lon, alt, vel, rumo, tempo) | `posicao` virou lat + lon |
| OBC liga e desliga o payload por GPIO | Comando na UART `A5 5A 01 FE` / `A5 5A 00 FF`, com o LIGAR repetido a cada 2 s | O Pi aceita os dois. O OBC não aciona os GPIOs: confirmar se as linhas existem na PCB |
| Downlink dos aviões a cada 10 s | A cada **5 s** (`PLD_DOWNLINK_MS`) | |
| `Telemetry_t` sem os dados extras | `char angulo_apontamento[6]` entre ADC e Baterias → **85 B** | `deploy_antena` já existia |
| Cabeçalhos `T` e `P` | Também `H` (trailer TCS, 33 B) e `Z` (azimute, 6 B, até 1/s) | |
| ADCS: comandos 1–4 | Também o 5 (reinício). Cada comando vai 2× (SoftwareSerial half-duplex) | Fazem parte do protocolo de estado |
