# Hermes-Integracao

Repositório de integração da Missão Hermes (POLISAT). Junta os quatro subsistemas como submódulos git e traz uma verificação automática de compatibilidade entre eles. O **OBC é a referência**.

| Pasta | Repositório | Branch acompanhada |
|---|---|---|
| `OBC/` | polisat-org/OBC | `main` |
| `ADCS/` | polisat-org/ADCS (privado) | `main` |
| `TTC-Hermes/` | polisat-org/TTC-Hermes | `main` |
| `PLD-Thermal-Hermes/` | polisat-org/PLD-Thermal-Hermes | `main` |

Resultado da análise: **[COMPATIBILIDADE.md](COMPATIBILIDADE.md)**.

## Clonar e atualizar

```bash
git clone --recurse-submodules <url deste repo>
# trazer a última versão das branches acompanhadas (definidas em .gitmodules)
git submodule update --remote
```

## Interfaces (resumo)

```
            USART1 9600                         USART2 9600
  TT&C  <-------------------->     OBC     <-------------------->  ADCS (Nano, SoftwareSerial D11/D12)
  ESP32   TC: 1 byte (bits 0-3)  STM32L476    OBC->ADCS: 1..5 (1 byte)
  +E32    TM: 'T' 85 B,            FreeRTOS   ADCS->OBC: "ddd.d" azimute, "SDBF!" estado
          'P' 2+28n, 'H' 33, 'Z' 6
                                     ^  USART3 115200
                                     |  OBC->PLD: A5 5A cmd ~cmd (01 liga, 00 desliga)
                                     v  PLD->OBC: 20 x Plane_t (204 B) + trailer TCS 32 B = 4112 B / 5 s
                               PLD (Raspberry Pi, hermes-simples + TCS)
```

## Verificação de compatibilidade

```bash
./checks/run_all.sh   # também gera relatorio/compatibilidade.html e relatorio/resultados.json
```

O script roda os testes de cada repositório e depois testes cruzados com o código real de cada lado:

- **PLD → OBC → TT&C:** gera o bloco de 4112 B com o `pack_planes` e o `TcsLeitor` do payload. O bloco passa por `payload_downlink.c` do OBC e os quadros resultantes pelo `ObcFrameParser` do TT&C.
- **OBC → TT&C:** monta o `Telemetry_t` do OBC com um valor diferente em cada campo e decodifica com o struct do TT&C.
- **ADCS → OBC → TT&C:** usa o `obc_link.cpp` do ADCS, compilado no PC com stubs de Arduino. Passa todos os azimutes de 000.0 a 359.9, intercalados com estados `SDBF!`, pelo `adcs_link.c` do OBC e depois pelo quadro `Z` do TT&C.
- **TT&C do satélite ↔ antena de solo:** o `cubesat_ttc.ino` e o `ground_ttc.ino` reais rodam lado a lado com o E32 simulado (`checks/radio_link.cpp`): quadros do OBC até a USB do PC, telecomandos até o OBC, perdas, TC durante downlink e um ciclo de missão a 2,4 e 9,6 kbps.
- **Antena de solo → interface de solo:** os quadros reais do OBC passam pelo `ground_ui/bridge/protocol.mjs`.
- **Configuração:** confere se os baud rates batem dos dois lados de cada UART.
- **Testes de cada repositório:** OBC (payload, ADCS e leitura de EPS com I2C simulado), PLD (Python) e `ground_ui` (parser).

Para comparar também outra branch do ADCS: `ADCS_REF=origin/<branch> ./checks/run_all.sh`.

Testes em hardware, par a par, com o OBC controlado pelo monitor serial: [`PLANO_TESTES.md`](PLANO_TESTES.md).

### Por partes

Passe uma ou mais partes; o resumo sai no terminal e o relatório não é regenerado:

```bash
./checks/run_all.sh adcs-obc            # um par
./checks/run_all.sh pld-obc obc-ttc     # vários
```

| Parte | O que testa |
|---|---|
| `obc`, `pld`, `ttc` | testes próprios de cada repositório |
| `uarts` | baud rates e UART do OBC usada por cada subsistema |
| `pld-obc` | bloco real do PLD → receptor do OBC → quadros `P`/`H` → parser do TT&C |
| `obc-ttc` | telemetria `T`, azimute `Z` e telecomandos entre OBC e TT&C |
| `adcs-obc` | protocolo ADCS ↔ OBC (azimute, estado `SDBF!`, reset) |
| `ttc-antena` | `cubesat_ttc.ino` × `ground_ttc.ino` pelo rádio E32 simulado |
| `antena-solo` | quadros reais do OBC → `ground_ui` (ponte e parser) |

Requisitos: `gcc`, `g++`, `python3`, `node`.
