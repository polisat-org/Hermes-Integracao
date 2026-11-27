"""Lê o log do run_all.sh (linhas @@) e gera relatorio/resultados.json e relatorio/compatibilidade.html.

Uso: python3 gera_pagina.py <log> <pasta relatorio>
"""
import base64
import json
import math
import sys
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
log, out = Path(sys.argv[1]), Path(sys.argv[2])

checks, versoes, metricas = [], [], {}
variante = None
for linha in log.read_text(encoding="utf-8", errors="replace").splitlines():
    if not linha.startswith("@@"):
        continue
    c = linha.split("\t")
    if c[0] == "@@V":
        variante = None if c[1] == "-" else c[1]
    elif c[0] == "@@R":
        versoes.append({"repo": c[1], "branch": c[2], "commit": c[3], "data": c[4]})
    elif c[0] == "@@M":
        metricas.setdefault(c[1], c[2:])
    elif c[0] == "@@":
        checks.append({"par": c[1], "ok": c[2] == "1", "msg": c[3], "variante": variante})

# O teste cruzado roda uma vez por versão do ADCS: os pares sem ADCS ficam só com a 1ª execução.
variantes = []
for ch in checks:
    if ch["variante"] and ch["variante"] not in variantes:
        variantes.append(ch["variante"])
principal = variantes[0] if variantes else None
vistos, final = set(), []
for ch in checks:
    tem_adcs = "ADCS" in ch["par"]
    if ch["variante"] and not tem_adcs:
        if ch["variante"] != principal:
            continue
        ch = {**ch, "variante": None}
    chave = (ch["par"], ch["msg"], ch["variante"])
    if chave in vistos:
        continue
    vistos.add(chave)
    final.append(ch)

# ---- métricas de enlace (estimativas a partir dos tamanhos reais dos quadros)
def ocupa(bytes_, baud):
    return bytes_ * 10 / baud   # 8N1 = 10 bits por byte

T, PMAX, H, Z, BLOCO = 91, 12 + 20 * 36, 33, 6, 4112
RDT_HDR, RDT_FRAG, ACK, ACK_DELAY = 14, 128, 14, 0.050
def no_ar(n):
    frags = math.ceil(n / RDT_FRAG)
    return n + frags * RDT_HDR + frags * ACK, frags
lora = []
for kbps in (2.4, 4.8, 9.6):
    seg = {}
    total_frags = 0
    for nome, n, vezes in (("P", PMAX, 1), ("H", H, 1), ("Z", Z, 5), ("T", T, 5 / 60)):
        b, f = no_ar(n)
        seg[nome] = b * vezes * 8 / (kbps * 1000)
        total_frags += f * vezes
    seg["ACK"] = total_frags * ACK_DELAY
    lora.append({"kbps": kbps, "seg": seg})

solo = metricas.get("solo_tamanhos", ["?", "?"]) + ["?", "?"]
num = lambda x: int(x) if x not in ("?", "", None) else None
dados = {
    "gerado": datetime.now().astimezone().strftime("%d/%m/%Y %H:%M"),
    "versoes": versoes,
    "variantes": variantes,
    "checks": final,
    "quadros": [
        {"nome": "Telemetria 'T'", "obc": T, "solo": num(solo[0])},
        {"nome": "Avião (registro)", "obc": 36, "solo": num(solo[1])},
        {"nome": "Térmico 'H'", "obc": H, "solo": num(solo[2])},
        {"nome": "Azimute 'Z'", "obc": Z, "solo": num(solo[3])},
    ],
    "uart_pld": [
        {"baud": 9600, "s": ocupa(BLOCO, 9600)},
        {"baud": 115200, "s": ocupa(BLOCO, 115200)},
    ],
    "uart_ttc": {"bytes": PMAX + H + 5 * Z + T / 12, "s": ocupa(PMAX + H + 5 * Z + T / 12, 9600)},
    "lora": lora,
    "azimutes": metricas.get("azimutes"),
}
out.mkdir(parents=True, exist_ok=True)
(out / "resultados.json").write_text(json.dumps(dados, ensure_ascii=False, indent=1), encoding="utf-8")

def data_uri(nome, mime):
    p = HERE / "img" / nome
    return f"data:{mime};base64," + base64.b64encode(p.read_bytes()).decode() if p.exists() else ""

html = (HERE / "pagina.html").read_text(encoding="utf-8")
html = (html.replace("__DATA__", json.dumps(dados, ensure_ascii=False))
            .replace("__IMG_CUBESAT__", data_uri("cubesat.jpg", "image/jpeg"))
            .replace("__IMG_RODA__", data_uri("adcs_roda.jpg", "image/jpeg"))
            .replace("__IMG_PATCH__", data_uri("hermes-patch.webp", "image/webp")))
(out / "compatibilidade.html").write_text(html, encoding="utf-8")

ok = sum(c["ok"] for c in final)
print(f"{ok} verificações OK, {len(final) - ok} falhas  ->  {out / 'compatibilidade.html'}")
pares = {}
for c in final:
    k = c["par"] + (f" [{c['variante']}]" if c["variante"] else "")
    pares.setdefault(k, [0, 0])[0 if c["ok"] else 1] += 1
for k, (a, b) in sorted(pares.items()):
    print(f"  {'OK  ' if b == 0 else 'FAIL'} {k:38s} {a} ok, {b} falha(s)")
sys.exit(1 if any(not c["ok"] for c in final if c["variante"] in (None, principal)) else 0)
