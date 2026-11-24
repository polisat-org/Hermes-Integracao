#!/usr/bin/env bash
# Roda a verificação de compatibilidade entre OBC, ADCS, TTC-Hermes e PLD-Thermal-Hermes.
#   ./checks/run_all.sh                 usa o que está checado em cada submódulo
#   ADCS_REF=origin/protocolo-estado ./checks/run_all.sh   testa o ADCS de outra branch
# Requer: gcc, g++, python3, node (para o teste do ground_ui).
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HERE="$ROOT/checks"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CORE="$ROOT/OBC/functionalCodes/stateMachineInVSCode/Core"
TTC="$ROOT/TTC-Hermes/firmware"
PLD="$ROOT/PLD-Thermal-Hermes/hermes-simples"
RESUMO=()
passo() { echo; echo "=================== $1"; }
anota() { RESUMO+=("$1"); }

for d in "$CORE" "$TTC" "$PLD" "$ROOT/ADCS/adcs_firmware"; do
  [ -d "$d" ] || { echo "falta $d: confira as branches dos submódulos (README.md)"; exit 2; }
done

# ---------------------------------------------------------------- 1. suítes de cada repo
passo "Testes do próprio OBC (bancadaStateMachine/tests)"
if bash "$ROOT/OBC/functionalCodes/bancadaStateMachine/tests/rodar.sh"; then anota "OK   testes do OBC"; else anota "FAIL testes do OBC"; fi

passo "Testes do próprio PLD (hermes-simples/tests)"
if (cd "$PLD" && python3 -m unittest discover -s tests -t . 2>&1 | tail -4); then anota "OK   testes do PLD"; else anota "FAIL testes do PLD"; fi

passo "Testes do próprio TT&C (ground_ui/bridge/protocol.test.mjs)"
if (cd "$ROOT/TTC-Hermes/ground_ui" && node --test bridge/protocol.test.mjs 2>&1 | tail -8); then anota "OK   testes do ground_ui"; else anota "FAIL testes do ground_ui"; fi

# ---------------------------------------------------------------- 2. configuração das UARTs
passo "Baud rates e UARTs"
baud_ttc=$(grep -oP '#define OBC_BAUD \K[0-9]+' "$TTC/cubesat_ttc/cubesat_ttc.ino")
baud_u1=$(awk '/huart1.Instance = USART1/{f=1} f&&/BaudRate/{print; exit}' "$CORE/Src/main.c" | grep -oP '= \K[0-9]+')
baud_u3=$(awk '/huart3.Instance = USART3/{f=1} f&&/BaudRate/{print; exit}' "$CORE/Src/main.c" | grep -oP '= \K[0-9]+')
baud_pld=$(grep -oP 'UART_BAUD: int = \K[0-9]+' "$PLD/hermes_simples/config.py")
baud_adcs=$(grep -oP 'UART_BAUD\s*=\s*\K[0-9]+' "$ROOT/ADCS/adcs_firmware/config.h")
baud_obc_adcs=$(grep -oP 'ADCS_BAUD\s+\K[0-9]+' "$CORE/Inc/adcs_link.h")
printf "  TT&C <-> OBC USART1 : TT&C %s / OBC %s\n" "$baud_ttc" "$baud_u1"
printf "  ADCS <-> OBC USART2 : ADCS %s / OBC %s\n" "$baud_adcs" "$baud_obc_adcs"
printf "  PLD  <-> OBC USART3 : PLD %s / OBC %s   (especificação da equipe: 9600)\n" "$baud_pld" "$baud_u3"
[ "$baud_ttc" = "$baud_u1" ] && anota "OK   baud TT&C/OBC = $baud_u1" || anota "FAIL baud TT&C $baud_ttc x OBC $baud_u1"
[ "$baud_adcs" = "$baud_obc_adcs" ] && anota "OK   baud ADCS/OBC = $baud_adcs" || anota "FAIL baud ADCS $baud_adcs x OBC $baud_obc_adcs"
[ "$baud_pld" = "$baud_u3" ] && anota "OK   baud PLD/OBC = $baud_u3 (difere dos 9600 da especificação)" || anota "FAIL baud PLD $baud_pld x OBC $baud_u3"

# ---------------------------------------------------------------- 3. teste cruzado
passo "Teste cruzado PLD -> OBC -> TT&C, ADCS -> OBC -> TT&C"
python3 "$HERE/gen_payload.py" "$PLD" "$OUT/bloco.bin" || { anota "FAIL gerar bloco do PLD"; }
gcc -std=gnu11 -Wall -c -I"$CORE/Inc" "$HERE/obc_side.c" -o "$OUT/obc_side.o"
gcc -std=gnu11 -c -I"$CORE/Inc" "$CORE/Src/payload_downlink.c" -o "$OUT/pd.o"
gcc -std=gnu11 -c -I"$CORE/Inc" "$CORE/Src/adcs_link.c" -o "$OUT/al.o"

roda_e2e() {   # $1 = pasta adcs_firmware, $2 = rótulo
  local adcs="$1" tem=0
  grep -q 'sendStatus' "$adcs/obc_link.h" && tem=1
  g++ -std=gnu++17 -Wall -Wno-unused-function -DADCS_TEM_ESTADO=$tem -I"$HERE/stubs" -I"$TTC/common" -I"$adcs" \
      "$HERE/e2e.cpp" "$adcs/obc_link.cpp" "$OUT/obc_side.o" "$OUT/pd.o" "$OUT/al.o" -lm -o "$OUT/e2e" \
    && FRAMES_DIR="$OUT" "$OUT/e2e" "$OUT/bloco.bin" && anota "OK   teste cruzado ($2)" || anota "FAIL teste cruzado ($2)"
}
ADCS_REF="${ADCS_REF:-}"
roda_e2e "$ROOT/ADCS/adcs_firmware" "ADCS $(git -C "$ROOT/ADCS" rev-parse --abbrev-ref HEAD)"
for ref in ${ADCS_REF:-origin/protocolo-estado}; do
  if git -C "$ROOT/ADCS" rev-parse -q --verify "$ref" >/dev/null; then
    mkdir -p "$OUT/adcs_ref" && git -C "$ROOT/ADCS" archive "$ref" adcs_firmware | tar -x -C "$OUT/adcs_ref"
    passo "Teste cruzado com o ADCS em $ref"
    roda_e2e "$OUT/adcs_ref/adcs_firmware" "ADCS $ref"
  fi
done

passo "OBC -> estação de solo (TTC-Hermes/ground_ui/bridge/protocol.mjs)"
if node "$HERE/ground_ui_check.mjs" "$ROOT/TTC-Hermes/ground_ui" "$OUT"; then anota "OK   ground_ui entende os quadros do OBC"; else anota "FAIL ground_ui não entende os quadros do OBC"; fi

passo "RESUMO"
printf '%s\n' "${RESUMO[@]}"
printf '%s\n' "${RESUMO[@]}" | grep -q '^FAIL' && exit 1 || exit 0
