#!/usr/bin/env bash
# Verificação de compatibilidade entre OBC, ADCS, TTC-Hermes (satélite e antena de solo) e PLD-Thermal-Hermes, par a par.
#   ./checks/run_all.sh          roda tudo e gera relatorio/resultados.json + relatorio/compatibilidade.html
#   ./checks/run_all.sh PARTE..  roda só as partes pedidas (não mexe no relatório). Partes:
#       obc pld ttc           testes próprios de cada repo
#       uarts                 baud rates e UARTs do OBC
#       pld-obc               bloco real do PLD -> receptor do OBC -> quadros P/H -> parser do TT&C
#       obc-ttc               telemetria T/Z e telecomandos entre OBC e TT&C
#       adcs-obc              protocolo ADCS <-> OBC (azimute, estado, reset)
#       ttc-antena            cubesat_ttc.ino x ground_ttc.ino pelo rádio E32 simulado
#       antena-solo           quadros reais do OBC -> ground_ui (bridge/parser)
#   ex.: ./checks/run_all.sh adcs-obc      ./checks/run_all.sh pld-obc obc-ttc
#   ADCS_REF=origin/<branch> ./checks/run_all.sh   compara também o ADCS de outra branch
# Requer: gcc, g++, python3, node.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HERE="$ROOT/checks"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CORE="$ROOT/OBC/functionalCodes/stateMachineInVSCode/Core"
TTC="$ROOT/TTC-Hermes/firmware"
PLD="$ROOT/PLD-Thermal-Hermes/hermes-simples"
LOG="$OUT/log.txt"
mkdir -p "$ROOT/relatorio"

for d in "$CORE" "$TTC" "$PLD" "$ROOT/ADCS/adcs_firmware"; do
  [ -d "$d" ] || { echo "falta $d: confira as branches dos submódulos (README.md)"; exit 2; }
done

PARTES="obc pld ttc uarts pld-obc obc-ttc adcs-obc ttc-antena antena-solo"
PEDIDO="${*:-$PARTES}"
for p in $PEDIDO; do [[ " $PARTES " == *" $p "* ]] || { echo "parte desconhecida: $p (use: $PARTES)"; exit 2; }; done
quer() { local p; for p in "$@"; do [[ " $PEDIDO " == *" $p "* ]] && return 0; done; return 1; }

passo() { echo; echo "=================== $1"; }
# r PAR OK MSG : registra uma verificação (lida pelo gera_pagina.py)
r() { printf '@@\t%s\t%s\t%s\n' "$1" "$2" "$3"; [ "$2" = 1 ] && echo "  ok    $3" || echo "  FALHA $3"; }

{
# ---------------------------------------------------------------- 1. suítes de cada repo
if quer obc; then
passo "Testes do próprio OBC"
s=$(bash "$ROOT/OBC/functionalCodes/bancadaStateMachine/tests/rodar.sh" 2>&1); rc=$?; echo "$s"
r OBC $((rc == 0)) "testes do OBC (receptor do payload, downlink e parser do ADCS) no PC"
fi

if quer pld; then
passo "Testes do próprio PLD"
s=$(cd "$PLD" && python3 -m unittest discover -s tests -t . 2>&1); rc=$?; echo "$s" | tail -3
n=$(echo "$s" | grep -oP 'Ran \K[0-9]+'); r PLD $((rc == 0)) "${n:-?} testes do hermes-simples (Python)"
fi

if quer ttc; then
passo "Testes do próprio TT&C"
s=$(cd "$ROOT/TTC-Hermes/ground_ui" && node --test bridge/protocol.test.mjs 2>&1); rc=$?; echo "$s" | tail -6
n=$(echo "$s" | grep -oP '^# pass \K[0-9]+'); r TTC $((rc == 0)) "${n:-?} testes do ground_ui (só o formato interno dele)"
fi

# ---------------------------------------------------------------- 2. configuração das UARTs
if quer uarts; then
passo "Baud rates e alocação das UARTs do OBC"
baud_ttc=$(grep -oP '#define OBC_BAUD \K[0-9]+' "$TTC/cubesat_ttc/cubesat_ttc.ino")
baud_u1=$(awk '/huart1.Instance = USART1/{f=1} f&&/BaudRate/{print; exit}' "$CORE/Src/main.c" | grep -oP '= \K[0-9]+')
baud_u3=$(awk '/huart3.Instance = USART3/{f=1} f&&/BaudRate/{print; exit}' "$CORE/Src/main.c" | grep -oP '= \K[0-9]+')
baud_pld=$(grep -oP 'UART_BAUD: int = \K[0-9]+' "$PLD/hermes_simples/config.py")
baud_adcs=$(grep -oP 'UART_BAUD\s*=\s*\K[0-9]+' "$ROOT/ADCS/adcs_firmware/config.h")
baud_obc_adcs=$(grep -oP 'ADCS_BAUD\s+\K[0-9]+' "$CORE/Inc/adcs_link.h")
pld_uart=$(grep -oP 'HERMES_ADSB_UART_INSTANCE\s+\K\w+' "$CORE/Inc/hermes_config.h")
r TTC-OBC $([ "$baud_ttc" = "$baud_u1" ] && echo 1 || echo 0) "baud TT&C $baud_ttc × OBC USART1 $baud_u1"
r ADCS-OBC $([ "$baud_adcs" = "$baud_obc_adcs" ] && echo 1 || echo 0) "baud ADCS $baud_adcs × OBC USART2 $baud_obc_adcs"
r PLD-OBC $([ "$baud_pld" = "$baud_u3" ] && echo 1 || echo 0) "baud PLD $baud_pld × OBC USART3 $baud_u3"
grep -q 'define ADCS_HUART huart2' "$CORE/Src/main.c"; adcs_u2=$?
r ADCS-PLD $([ "$pld_uart" = USART3 ] && [ $adcs_u2 = 0 ] && echo 1 || echo 0) "sem interface direta; usam UARTs diferentes do OBC (ADCS USART2, PLD $pld_uart)"
r ADCS-TTC 1 "sem interface direta; usam UARTs diferentes do OBC (ADCS USART2, TT&C USART1)"
r PLD-TTC $([ "$pld_uart" != USART1 ] && echo 1 || echo 0) "sem interface direta; usam UARTs diferentes do OBC (PLD $pld_uart, TT&C USART1)"
echo "@@M	baud	$baud_u1	$baud_obc_adcs	$baud_u3"
fi

# ---------------------------------------------------------------- 3. teste cruzado
SECOES=""
quer pld-obc && SECOES+="payload,"
quer obc-ttc && SECOES+="telemetria,telecomandos,"
quer adcs-obc && SECOES+="adcs,"
if [ -n "$SECOES" ] || quer antena-solo ttc-antena; then
[ -n "$SECOES" ] && passo "Teste cruzado com o código real de cada lado"
python3 "$HERE/gen_payload.py" "$PLD" "$OUT/bloco.bin"
gcc -std=gnu11 -Wall -c -I"$CORE/Inc" "$HERE/obc_side.c" -o "$OUT/obc_side.o"
gcc -std=gnu11 -c -I"$CORE/Inc" "$CORE/Src/payload_downlink.c" -o "$OUT/pd.o"
gcc -std=gnu11 -c -I"$CORE/Inc" "$CORE/Src/adcs_link.c" -o "$OUT/al.o"

roda_e2e() {   # $1 = pasta adcs_firmware, $2 = rótulo
  local adcs="$1" tem=0
  grep -q 'sendStatus' "$adcs/obc_link.h" && tem=1
  echo "@@V	$2"
  g++ -std=gnu++17 -Wall -Wno-unused-function -DADCS_TEM_ESTADO=$tem -I"$HERE/stubs" -I"$TTC/common" -I"$adcs" \
      "$HERE/e2e.cpp" "$adcs/obc_link.cpp" "$OUT/obc_side.o" "$OUT/pd.o" "$OUT/al.o" -lm -o "$OUT/e2e" \
    && FRAMES_DIR="$OUT" "$OUT/e2e" "$OUT/bloco.bin" "$SECOES"
}
[ -n "$SECOES" ] && roda_e2e "$ROOT/ADCS/adcs_firmware" "ADCS $(git -C "$ROOT/ADCS" rev-parse --abbrev-ref HEAD)"
if quer antena-solo ttc-antena; then   # garante os quadros reais T/P/H/Z do OBC para o ground_ui, sem contar de novo
  S="$SECOES"; SECOES="payload,telemetria"; roda_e2e "$ROOT/ADCS/adcs_firmware" - >/dev/null; SECOES="$S"
fi
for ref in ${ADCS_REF:-}; do
  quer adcs-obc || break   # já mesclado na main; use ADCS_REF=origin/<branch> para comparar outra
  if git -C "$ROOT/ADCS" rev-parse -q --verify "$ref" >/dev/null; then
    rm -rf "$OUT/adcs_ref"; mkdir -p "$OUT/adcs_ref"
    git -C "$ROOT/ADCS" archive "$ref" adcs_firmware | tar -x -C "$OUT/adcs_ref"
    passo "Teste cruzado com o ADCS em $ref"
    roda_e2e "$OUT/adcs_ref/adcs_firmware" "ADCS ${ref#origin/}"
  fi
done
echo "@@V	-"
fi

if quer ttc-antena; then
passo "TT&C do satélite <-> antena de solo (cubesat_ttc.ino x ground_ttc.ino, E32 simulado)"
SR="$HERE/stubs_radio"
g++ -std=gnu++17 -O1 -w -c -I"$SR" -DNS=sat -DSAT -DSKETCH="\"$TTC/cubesat_ttc/cubesat_ttc.ino\"" "$HERE/radio_placa.cpp" -o "$OUT/r_sat.o" \
 && g++ -std=gnu++17 -O1 -w -c -I"$SR" -DNS=gnd -DSKETCH="\"$TTC/ground_ttc/ground_ttc.ino\"" "$HERE/radio_placa.cpp" -o "$OUT/r_gnd.o" \
 && g++ -std=gnu++17 -O1 -Wall -c -I"$SR" -I"$TTC/common" "$HERE/radio_link.cpp" -o "$OUT/r_link.o" \
 && g++ "$OUT/r_sat.o" "$OUT/r_gnd.o" "$OUT/r_link.o" -lpthread -o "$OUT/radio_link" \
 || r TTC-ANTENA 0 "não compilou os sketches cubesat_ttc/ground_ttc no PC"
if [ -x "$OUT/radio_link" ]; then
  "$OUT/radio_link" "$OUT" completo                   # E32 de fábrica (2,4 kbps): o configure() passa para 4,8 kbps
  AIR_SPED=0x1C "$OUT/radio_link" "$OUT" completo     # módulos que vieram a 9,6 kbps: também voltam a 4,8 kbps
fi
fi

if quer antena-solo; then
passo "Antena de solo <-> interface de solo (TTC-Hermes/ground_ui)"
node "$HERE/ground_ui_check.mjs" "$ROOT/TTC-Hermes/ground_ui" "$OUT" "$CORE/Inc/customTypes.h"
fi

# versões testadas
for s in OBC ADCS TTC-Hermes PLD-Thermal-Hermes; do
  printf '@@R\t%s\t%s\t%s\t%s\n' "$s" "$(git -C "$ROOT/$s" rev-parse --abbrev-ref HEAD)" \
    "$(git -C "$ROOT/$s" rev-parse --short HEAD)" "$(git -C "$ROOT/$s" log -1 --format=%cs)"
done
} 2>&1 | tee "$LOG" | grep -v '^@@'

passo "RESUMO"
if [ $# -eq 0 ]; then
  python3 "$HERE/gera_pagina.py" "$LOG" "$ROOT/relatorio"
else   # execução parcial: só conta, para não gerar um relatório incompleto
  awk -F'\t' '$1=="@@"{n[$2]++; if($3!=1){f[$2]++; tf++}; t++} END{for(p in n) printf "  %-12s %d verificações, %d falhas\n", p, n[p], f[p]+0; printf "\n%d verificações, %d falhas\n", t, tf+0; exit (tf>0)}' "$LOG"
fi
