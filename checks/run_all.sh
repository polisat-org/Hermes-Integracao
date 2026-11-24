#!/usr/bin/env bash
# Verificação de compatibilidade entre OBC, ADCS, TTC-Hermes (satélite e antena de solo) e PLD-Thermal-Hermes, par a par.
#   ./checks/run_all.sh          roda tudo e gera relatorio/resultados.json + relatorio/compatibilidade.html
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

passo() { echo; echo "=================== $1"; }
# r PAR OK MSG : registra uma verificação (lida pelo gera_pagina.py)
r() { printf '@@\t%s\t%s\t%s\n' "$1" "$2" "$3"; [ "$2" = 1 ] && echo "  ok    $3" || echo "  FALHA $3"; }

{
# ---------------------------------------------------------------- 1. suítes de cada repo
passo "Testes do próprio OBC"
s=$(bash "$ROOT/OBC/functionalCodes/bancadaStateMachine/tests/rodar.sh" 2>&1); rc=$?; echo "$s"
r OBC $((rc == 0)) "testes do OBC (receptor do payload, downlink e parser do ADCS) no PC"

passo "Testes do próprio PLD"
s=$(cd "$PLD" && python3 -m unittest discover -s tests -t . 2>&1); rc=$?; echo "$s" | tail -3
n=$(echo "$s" | grep -oP 'Ran \K[0-9]+'); r PLD $((rc == 0)) "${n:-?} testes do hermes-simples (Python)"

passo "Testes do próprio TT&C"
s=$(cd "$ROOT/TTC-Hermes/ground_ui" && node --test bridge/protocol.test.mjs 2>&1); rc=$?; echo "$s" | tail -6
n=$(echo "$s" | grep -oP '^# pass \K[0-9]+'); r TTC $((rc == 0)) "${n:-?} testes do ground_ui (só o formato interno dele)"

# ---------------------------------------------------------------- 2. configuração das UARTs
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

# ---------------------------------------------------------------- 3. teste cruzado
passo "Teste cruzado com o código real de cada lado"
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
    && FRAMES_DIR="$OUT" "$OUT/e2e" "$OUT/bloco.bin"
}
roda_e2e "$ROOT/ADCS/adcs_firmware" "ADCS $(git -C "$ROOT/ADCS" rev-parse --abbrev-ref HEAD)"
for ref in ${ADCS_REF:-}; do   # já mesclado na main; use ADCS_REF=origin/<branch> para comparar outra
  if git -C "$ROOT/ADCS" rev-parse -q --verify "$ref" >/dev/null; then
    rm -rf "$OUT/adcs_ref"; mkdir -p "$OUT/adcs_ref"
    git -C "$ROOT/ADCS" archive "$ref" adcs_firmware | tar -x -C "$OUT/adcs_ref"
    passo "Teste cruzado com o ADCS em $ref"
    roda_e2e "$OUT/adcs_ref/adcs_firmware" "ADCS ${ref#origin/}"
  fi
done
echo "@@V	-"

passo "TT&C do satélite <-> antena de solo (cubesat_ttc.ino x ground_ttc.ino, E32 simulado)"
SR="$HERE/stubs_radio"
g++ -std=gnu++17 -O1 -w -c -I"$SR" -DNS=sat -DSAT -DSKETCH="\"$TTC/cubesat_ttc/cubesat_ttc.ino\"" "$HERE/radio_placa.cpp" -o "$OUT/r_sat.o" \
 && g++ -std=gnu++17 -O1 -w -c -I"$SR" -DNS=gnd -DSKETCH="\"$TTC/ground_ttc/ground_ttc.ino\"" "$HERE/radio_placa.cpp" -o "$OUT/r_gnd.o" \
 && g++ -std=gnu++17 -O1 -Wall -c -I"$SR" -I"$TTC/common" "$HERE/radio_link.cpp" -o "$OUT/r_link.o" \
 && g++ "$OUT/r_sat.o" "$OUT/r_gnd.o" "$OUT/r_link.o" -lpthread -o "$OUT/radio_link" \
 || r TTC-ANTENA 0 "não compilou os sketches cubesat_ttc/ground_ttc no PC"
if [ -x "$OUT/radio_link" ]; then
  "$OUT/radio_link" "$OUT" completo                   # E32 de fábrica: 2,4 kbps, canal 0x17
  AIR_SPED=0x1C "$OUT/radio_link" "$OUT" ciclo        # mesma carga com os dois módulos a 9,6 kbps
fi

passo "Antena de solo <-> interface de solo (TTC-Hermes/ground_ui)"
node "$HERE/ground_ui_check.mjs" "$ROOT/TTC-Hermes/ground_ui" "$OUT" "$CORE/Inc/customTypes.h"

# versões testadas
for s in OBC ADCS TTC-Hermes PLD-Thermal-Hermes; do
  printf '@@R\t%s\t%s\t%s\t%s\n' "$s" "$(git -C "$ROOT/$s" rev-parse --abbrev-ref HEAD)" \
    "$(git -C "$ROOT/$s" rev-parse --short HEAD)" "$(git -C "$ROOT/$s" log -1 --format=%cs)"
done
} 2>&1 | tee "$LOG" | grep -v '^@@'

passo "RESUMO"
python3 "$HERE/gera_pagina.py" "$LOG" "$ROOT/relatorio"
