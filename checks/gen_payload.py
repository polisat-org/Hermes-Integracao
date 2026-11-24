"""Gera o bloco que o Raspberry (PLD-Thermal-Hermes/hermes-simples) manda ao OBC a cada 5 s,
usando o CÓDIGO REAL do payload (pack_planes + TcsLeitor.trailer), e grava em argv[2].

Uso: python3 gen_payload.py <dir hermes-simples> <saida.bin>

Cenário (o teste em C++ confere os mesmos números do lado TT&C):
  slot 0: E48C01, posição -23.55/-46.63, 35000 ft, 450.5 kt, 90°, met 12.5 s, seen_pos 1.5 s
  slot 1: 4B1817, sem posição, 1000 ft, 120 kt
  slot 2: ICAO não inteiro (1234.5) -> o OBC deve descartar
  slots 3..19: vazios (preenchidos por pack_planes)
  trailer TCS: sondas 20.50 / 21.00 / -1.25 / 22.00 °C, duty 40 % / 0 %, linha de 1 s atrás
"""
import sys
import tempfile
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, sys.argv[1])
from hermes_simples.plane import pack_planes, BUFFER_SIZE  # noqa: E402
from hermes_simples.tcs_link import TcsLeitor, TRAILER_SIZE  # noqa: E402

planes = [
    {"icaoID": 0xE48C01, "met_s": 12.5, "lat": -23.55, "lon": -46.63, "alt_baro": 35000,
     "gs": 450.5, "track": 90.0, "seen_pos": 1.5, "flight": "GLO1234"},
    {"icaoID": 0x4B1817, "met_s": 20.0, "alt_baro": 1000, "gs": 120},
    {"icaoID": 1234.5, "met_s": 1.0, "lat": 0.0, "lon": 0.0},
]
block = pack_planes(planes)
assert len(block) == BUFFER_SIZE == 4080

agora = datetime(2026, 11, 21, 3, 0, 0, tzinfo=timezone(timedelta(hours=-3)))
cab = ("t_s,hora,sonda1_bruta,sonda2_bruta,sonda1,sonda2,duty_A,situacao_A,"
       "sonda3_bruta,sonda4_bruta,sonda3,sonda4,duty_B,situacao_B\n")
hora = (agora - timedelta(seconds=1)).isoformat()
linha = f"1511.1,{hora},20.5,21.0,20.5,21.0,0.40,1,-1.25,22.0,-1.25,22.0,0.0,0\n"
with tempfile.TemporaryDirectory() as d:
    Path(d, "tcs-20261121-020000.csv").write_text(cab + linha)
    trailer = TcsLeitor(d, agora=lambda: agora).trailer(True, 2)
assert len(trailer) == TRAILER_SIZE == 32

Path(sys.argv[2]).write_bytes(block + trailer)
print(f"bloco do payload: {len(block)} B + trailer TCS {len(trailer)} B = {len(block) + len(trailer)} B")
