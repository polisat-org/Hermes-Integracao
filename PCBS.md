# PCBs × firmware (Missão Hermes)

Análise de 26/11/2026 dos projetos Altium em `Downloads/PCBs para análise` (TT&C, Payload, EPS2025, painel solar)
e do `pbc_obc.PcbDoc`, comparados com o firmware de cada repositório. Fonte: redes gravadas nos `.PcbDoc`; no OBC,
conferido também no cobre dos Gerbers. ADCS: `Documents/ADCS/pcb/PCB_LASC_v1.0.kicad_pcb` (KiCad).

## Barramento (J1 = 48 pinos, J2 = 40 pinos)

| Pino | OBC | TT&C | Payload | EPS | ADCS |
|---|---|---|---|---|---|
| J1-01 | PB11 (USART3 RX) | — | Pi TXD (GPIO14, pino 8) | — | — |
| J1-02 | PB10 (USART3 TX) | — | Pi RXD (GPIO15, pino 10) | — | — |
| J1-07 | PA2 (USART2 TX, ADCS) | — | — | — | Nano D12 (RX) |
| J1-13 | PA3 (USART2 RX, ADCS) | — | — | — | Nano D11 (TX) |
| J1-18 | I2C1 SCL (PB8) | — | — | SCL (pull-up 10 kΩ a 5 V) | — |
| J1-19 | PA10 (USART1 RX) | ESP TX0 | — | — | — |
| J1-22 | I2C1 SDA (PB9) | — | — | SDA (pull-up 10 kΩ a 5 V) | — |
| J2-01 | GND | — | — | GND | — |
| J2-07 | 3,3 V | — | — | 3V3 | — |
| J2-10 | PC0 (TTC_BUSY) | ESP GPIO13 | Pi GPIO12 (pino 32) | — | — |
| J2-12 | PC2 (PL_END) | — | Pi GPIO13 (pino 33) | — | — |
| J2-14 | PA0 (PL_START) | — | Pi GPIO5 (pino 29) | — | — |
| J2-18 | PA9 (USART1 TX) | ESP RX0 | — | — | — |
| J2-21 | — | — | Pi 5 V (pino 4) | 5VN (5 V medido) | — |
| J2-27 | 13,8 V | — | 13V8N (aquecedores) | 13V8N | — |
| J2-33 | — | VCC (VIN do ESP + E32) | — | 3V3 | — |
| J2-39 | — | GND | — | GND | — |
| J2-40 | — | — | GND | — | — |
| J1-08 | — | — | — | — | Nano D12 (RX), junto com J1-07 |
| J1-14 | — | — | — | — | Nano D11 (TX), junto com J1-13 |
| J1-29, J1-30 | — | — | — | — | +5 V |
| J2-06 | — | — | — | — | GND |
| J2-26 | — | — | — | — | +5 V |

## Pendências de hardware

| # | Placa | Problema | Situação |
|---|---|---|---|
| A1 | ADCS / EPS | ADCS pega 5 V em J1-29/30 e J2-26 e GND só em J2-06; o EPS entrega 5 V em J2-21 e GND em J2-01/39. Sem 5 V e **sem GND em comum pelo barramento**: a UART com o OBC não tem referência. | **Corrigir** |
| A2 | ADCS / painel solar | O conector `ADCS` do painel leva a **saída do painel** (até ~8 V), não o LDR (que está sem ligação). No ADCS, os conectores FRONTAL/TRASEIRO/DIREITO/ESQUERDO ligam o pino 1 direto no A0/A1 do Nano: ligar o painel ali passa de 5 V numa entrada analógica e pode queimar o Nano. | **Não ligar até corrigir** |
| A3 | ADCS | O +5 V do Nano/MPU está ligado à saída auxiliar +5 VDC do ESCON (feita para os sensores Hall, pouca corrente) e ao barramento. Duas fontes no mesmo ponto quando o barramento tiver 5 V. | Conferir |
| A4 | ADCS | Motor (ESCON) alimentado por um JST "14.8V" com fusível de 4 A, não pelo 13,8 V do barramento (J2-27). Definir de onde vem esse cabo. | Conferir |
| A5 | ADCS | Divisor dos LDRs com R1/R2 = **100 Ω** para o GND: com o LDR em kΩ, o A0/A1 fica em dezenas de mV (poucos passos do ADC). Provável 10 kΩ. | Conferir |
| C2 | Payload / EPS | GND da carga útil só no J2-40, que o EPS não liga ao GND (GND do barramento em J2-1/39). | **Corrigir** |
| C3 | TT&C | VCC no J2-33 (3V3). Com 3,3 V no VIN o regulador da DevKit não sustenta o ESP32. Levar ao J2-21 (5 V). | **Corrigir** (modificação na PCB) |
| C1 | EPS | No arquivo, a saída do boost de 5 V (rede `5V`) não chega ao shunt do barramento (`5VP`). Na placa real o 5 V chega: arquivo desatualizado. | Atualizar o projeto |
| I2 | Payload | J2-10 (TTC_BUSY) também vai ao GPIO12 do Pi. O código do Pi não usa esse pino; se um dia virar saída, briga com o ESP. | Manter o GPIO12 como entrada, ou cortar a trilha |
| I5 | EPS | Footprint `MP2723GQC`, peça `MP2733GQC` na biblioteca. Provavelmente só o nome do footprint. | Conferir a marcação do chip soldado |
| PP1 | EPS | MAX17048: pino 2 (CELL) sem ligação nos dois chips. A medição da bateria é feita nesse pino. | Conferir no datasheet / medir |
| PP2 | EPS / OBC | Pull-ups do I2C principal a 5 V (EPS, 10 kΩ) contra 3,3 V (OBC, 4,7 kΩ): linha alta em ~3,8 V. STM32 (PB8/PB9 tolerantes a 5 V) e DS3231 suportam; o BME280 fica acima do recomendado (3,6 V), abaixo do máximo absoluto. | Anotado: mudar os pull-ups do EPS para 3,3 V |
| PP4 | OBC | DS3231: VBAT (pino 14) solto. O datasheet pede GND quando não usado; sem bateria a hora se perde a cada queda. | Anotado |
| PP5 | TT&C | Portas isoladas dos híbridos QCN-3+ terminadas em 4,7 kΩ (R1/R2); terminação usual é 50 Ω. Conferir também se o QCN-3+ cobre 433 MHz. | Anotado |
| PP6 | Painel solar | LDR sem nenhuma ligação. | Anotado |
| PP7 | EPS, Payload | Designadores repetidos (EPS: três `U?`, dois `IC1`, sete `J4`, resistores e capacitores; Payload: dois `Q1`, `R100`, `R10k`). | Anotado: renumerar antes da próxima BOM |
| PP3 | OBC | BME280 com VDDIO/CSB alimentados pelas linhas do I2C (via R7/R8), não pelo 3,3 V. Funciona. | Ignorado |
| — | OBC | PA9 e PA10 com o mesmo nome de rede (`TTC_UART_TX`); no cobre são separados (J2-18 e J1-19). | Só o nome |
| I4 | EPS | O INA3221 do canal 2 do multiplexador mede os painéis solares (SP1/SP3); o firmware do OBC o chama de "tensões dos barramentos". | Anotado |

## Firmware ajustado à PCB (26/11)

- **TT&C** (`cubesat_ttc`): `TTC_BUSY` no GPIO13 (o que a PCB liga ao J2-10); LED de status no GPIO2 (LED da DevKit).
- **OBC**: lê o `TTC_BUSY` (PC0, entrada com pull-down). Antes de `T`, `P` e `H` espera o TT&C livre por até 2 s
  (depois manda assim mesmo; o TT&C guarda 1 KB). O `Z` (azimute, 1/s) é descartado se o TT&C estiver ocupado.
- **Payload** (`hermes-simples`): missão liga/desliga só pela UART; os GPIOs ON/OFF (27/22) foram removidos.
  As linhas PL_START/PL_END (J2-14/12) ficam sem uso nos dois lados.

## Deploy das antenas (OBC, 26/11)

- Antena 1: `CTRL_ANT_1` = PA15 (J3-01), fim de curso `MT_1` = PC12 (J3-10).
  Antena 2: `CTRL_ANT_2` = PC10 (J3-02), fim de curso `MT_2` = PC11 (J3-07).
- `CTRL_ANT_n` em alto liga o MOSFET. O fio pressiona um botão ligado ao GND: `MT_n` baixo = fio inteiro;
  alto (pull-up interno do STM32) = fio rompeu.
- Uma antena por vez: queima até `MT_n` subir ou 15 s. Antena com `MT_n` já em alto é pulada.
- `deploy_antena` na telemetria só vai a 1 com as duas abertas; senão um novo TC de deploy tenta de novo.
- Na bancada, sem a placa de deploy, `MT_n` fica em alto pelo pull-up: o deploy termina sem queimar nada.
- **Atenção (hardware):** depois de um reset, o PA15 é JTDI e tem pull-up interno até o firmware configurá-lo
  (alguns ms no boot). Se o gate do MOSFET da antena 1 não tiver pull-down próprio na placa de deploy, ele pode
  conduzir por esse instante a cada reset do OBC. Conferir a placa de deploy.
