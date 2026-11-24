# Compatibilidade entre OBC, ADCS, TT&C e PLD (Missão Hermes)

Análise de 24/11/2026. O OBC é a referência: cada interface foi conferida contra o que o firmware do OBC envia e espera.
Os itens marcados como **testado** foram verificados com o código real dos dois lados (`checks/run_all.sh`); os outros vêm da leitura do código.

## Versões analisadas

| Repo | Branch | Commit | Observação |
|---|---|---|---|
| OBC | `adcs_integration` | `7e6326f` | `functionalCodes/stateMachineInVSCode` (FreeRTOS). Contém `payload_integration`. A `main` ainda não tem nada da integração. |
| ADCS | `main` | `5f92e5a` | Falta o protocolo de estado: ele está só em `protocolo-estado` (`cfd5632`). |
| TTC-Hermes | `integracao-obc` | `7f3f69e` | A `main` só tem o README. |
| PLD-Thermal-Hermes | `integracao-hermes-tcs` | `5545475` | `hermes-simples/`. A `main` usa outro protocolo (veja abaixo). |

## Resumo

| Interface | UART do OBC | Situação |
|---|---|---|
| TT&C → OBC (telecomandos) | USART1, 9600 | ✅ compatível (byte 0x00–0x0F, bits Mission/Deploy/Detumbling/Pointing) |
| OBC → TT&C, quadros `T` `P` `H` `Z` (firmware do satélite) | USART1, 9600 | ✅ compatível, **testado** byte a byte |
| OBC → TT&C → **estação de solo** (`ground_ui`) | – | ❌ **incompatível**, **testado**: o decoder do solo usa o formato antigo |
| OBC ↔ ADCS: comandos 1–4 e azimute `ddd.d` | USART2, 9600 | ✅ compatível, **testado** com todos os azimutes de 000.0 a 359.9 |
| OBC ↔ ADCS: estado `SDBF!` e comando 5 | USART2, 9600 | ❌ **ADCS `main` não implementa**; ✅ `protocolo-estado` implementa (**testado**) |
| PLD → OBC: bloco de 4080 B + trailer TCS de 32 B | USART3, 115200 | ✅ compatível, **testado** (código Python real → C do OBC → TT&C) |
| OBC → PLD: liga/desliga `A5 5A cmd ~cmd` | USART3, 115200 | ✅ compatível (o PLD também aceita os GPIOs) |

## Problemas que impedem a integração

### 1. ADCS `main` sem o protocolo de estado (crítico)
O OBC espera o heartbeat `SDBF!` a cada 2 s e depois de cada comando. Sem ele, conta uma falha a cada 5 s e, depois de 5 falhas, manda o comando 5 (reinício) e reenvia os pedidos. Isso acontece de novo a cada minuto. A `main` do ADCS não manda `SDBF!` e ignora o comando 5. Com a `main`, o detumbling e a busca até funcionam, mas o OBC fica em "ADCS sem resposta" o tempo todo e reenvia comandos sem parar.
**Correção:** fazer o merge de `protocolo-estado` na `main` do ADCS. O merge não tem conflitos; o commit `5f92e5a` ("Update configs") só altera config, README e escon.

### 2. Estação de solo (`TTC-Hermes/ground_ui`) desatualizada (crítico para a demonstração)
O `ground_ttc.ino` repassa à USB exatamente os quadros do OBC. Já o `ground_ui/bridge/protocol.mjs` (último commit em 19/11) ainda espera:
- `T` com 79 B (formato antigo, com timestamp/uptime/giroscópio). O OBC manda 85 B (`Telemetry_t` de `customTypes.h`);
- avião de 16 B. O OBC manda `PlaneDown_t` de 28 B;
- e não conhece `H` (TCS) nem `Z` (azimute).

Teste: os quatro quadros reais do OBC são descartados como ruído. O próprio teste do `ground_ui` passa, porque testa o formato antigo contra ele mesmo.
O firmware do TT&C (`common/telemetry.h`) já está certo, então dá para portar de lá. A interface da bancada do OBC (`bancadaStateMachine/bridge/obc.mjs`) também já decodifica os 85 B.

### 3. Duas linhas do OBC divergentes
- `adcs_integration` → `stateMachineInVSCode`: tem toda a integração (TT&C, ADCS, payload, TCS), mas o housekeeping só lê BME280 e DS3231. **Todos os campos de EPS da telemetria vão com 0** (tensões, correntes, painéis, carregadores, baterias).
- `code_state_machine` → `board_obc`: é o firmware da PCB real. Lê o EPS (INA3221, MAX17048 e MP2733 atrás do MUX PCA9548A), mas não tem máquina de estados nem integração. Usa as três UARTs a **115200** e um `telemetryFull` diferente (não é `packed`, tem `temperatura_externa` e não tem umidade, pressão nem ângulo).

**Correção:** levar os drivers de EPS e o MUX do `board_obc` para o housekeeping do `stateMachineInVSCode`, e não usar o struct do `board_obc` no downlink. A PCB precisa da USART1 e da USART2 a 9600; o `stateMachineInVSCode` já faz isso, e a USART2 só vai para o ADCS sem `-DBANCADA_ADCS_UART4`.

### 4. PLD `main` usa outro protocolo
`PLD-Thermal-Hermes/main` (`hermes/protocol/frames.py`) usa quadros `AA 55` com cabeçalho e CRC. O OBC espera o bloco cru de 4112 B do `hermes-simples`. Por isso, só a branch `integracao-hermes-tcs` funciona com o OBC.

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
| ADCS: comandos 1–4 | Também o 5 (reinício). Cada comando vai 2× (SoftwareSerial half-duplex) | Fazem parte do protocolo de estado (item 1) |

## Riscos (não testados, vistos no código)

- **Capacidade do LoRa.** A cada 5 s o OBC manda `P` (até 562 B) + `H` (33 B) + 5 × `Z` (6 B), cada um como uma mensagem RDT com ACK (stop-and-wait, fragmentos de 128 B). A 2,4 kbps o próprio `docs/analise_ttc.md` aponta saturação. Enquanto `rdt.sendMessage` bloqueia (até 5 × 2,5 s por fragmento com perdas), o `serviceCommands` não roda: telecomandos atrasam, e a UART de 1 KB do ESP32 pode transbordar. O OBC não lê o `TTC_BUSY_PIN`. Sugestões: mandar o `Z` só quando o azimute mudar (ele já vai na telemetria), subir o air rate (4,8/9,6 kbps) ou fazer o OBC respeitar o pino BUSY.
- **Telecomando com Deploy.** Se o bit Deploy estiver ligado (e o deploy ainda não foi feito), o OBC **ignora os outros bits do mesmo comando** (`return` em `handleTelecommand`). Ex.: `0b0011` só faz deploy; a missão só liga no próximo telecomando. Isso segue a especificação ("liga deploy"), mas a estação de solo precisa reenviar depois.
- **Deploy é um stub.** `StartDeployTask` só gera `EVT_DEPLOY_DONE`, sem acionar nada.
- Detalhes: o README do ADCS diz `ESCON_READY_CHECK = true`, mas o `config.h` tem `false`. O comentário de `hermes_config.h` fala em 4080 B, mas o DMA recebe 4112 B.

## Ordem sugerida
1. ADCS: merge de `protocolo-estado` → `main`.
2. TT&C: atualizar `ground_ui/bridge/protocol.mjs` para `T` = 85 B, avião = 28 B, `H` e `Z` (copiar de `firmware/common/telemetry.h`).
3. OBC: juntar a leitura de EPS do `board_obc` ao `stateMachineInVSCode` e levar a integração para a `main`.
4. PLD: levar `integracao-hermes-tcs` para a `main` (ou documentar que a `main` está obsoleta).
5. Atualizar a especificação (tabela acima) e decidir sobre GPIO × UART para o payload.
6. Rodar `./checks/run_all.sh` depois de cada passo.
