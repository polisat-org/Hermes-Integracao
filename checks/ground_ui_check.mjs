// Estação de solo (TTC-Hermes/ground_ui) contra o OBC.
//  Downlink: o ground_ttc.ino entrega à USB cada mensagem RDT sem alteração, ou seja, exatamente
//  os quadros do OBC. Os quadros REAIS (gravados por e2e com FRAMES_DIR) passam pelo StreamParser.
//  Uplink: o encodeCommand e os bits dos botões (types.ts) são comparados com customTypes.h do OBC.
// Uso: node ground_ui_check.mjs <ground_ui> <pasta com T.bin P.bin H.bin Z.bin> <customTypes.h>
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const [ui, dir, customTypes] = process.argv.slice(2);
const proto = await import(pathToFileURL(path.join(ui, 'bridge', 'protocol.mjs')).href);
let falhas = 0;
const check = (par, ok, msg) => {
  console.log(`  ${ok ? 'ok   ' : 'FALHA'} ${msg}`);
  console.log(`@@\t${par}\t${ok ? 1 : 0}\t${msg}`);
  if (!ok) falhas++;
};

// ---- downlink
const nomes = { T: 'telemetria', P: 'aviões', H: 'térmico (TCS)', Z: 'azimute' };
const esperado = { T: 'telemetry', P: 'payload', H: 'thermal', Z: 'azimuth' };
for (const k of ['T', 'P', 'H', 'Z']) {
  const q = fs.readFileSync(path.join(dir, `${k}.bin`));
  const ev = new proto.StreamParser().push(new Uint8Array(q), 0).filter((e) => e.kind !== 'noise' && e.kind !== 'console');
  const viu = ev.map((e) => e.kind).join(',') || 'nada';
  // além do tipo, confere campos conhecidos (valores do obc_build_T / bloco do payload / "270.5")
  const e = ev[0] ?? {};
  const campos = {
    T: () => e.data.tensao_bateria_1 === 3201 && e.data.carga_bateria_2 === 3304 && e.data.angulo_apontamento === '270.5'
      && e.data.taxa_carga_descarga_bateria_1 === -35 && Math.abs(e.data.tensao_13v8 - 12.5) < 1e-4,
    P: () => e.planes.length === q[1] && e.planes.every((p) => p.icao > 0),
    H: () => e.data.crc_ok && e.data.magic === 'TCS1',
    Z: () => e.value === 270.5,
  };
  const ok = ev.length === 1 && ev[0].kind === esperado[k] && campos[k]();
  check('ANTENA-SOLO', ok, `quadro '${k}' (${nomes[k]}, ${q.length} B) do OBC, repassado pela antena: o ground_ui reconheceu ${ok ? esperado[k] : `"${viu}" (descartou como ruído)`}`);
}
// USB entre o ESP32 da antena (ground_ttc.ino) e a ponte do ground_ui (bridge/server.mjs)
const ino = fs.readFileSync(path.join(ui, '..', 'firmware', 'ground_ttc', 'ground_ttc.ino'), 'utf8');
const srv = fs.readFileSync(path.join(ui, 'bridge', 'server.mjs'), 'utf8');
const bAntena = Number((ino.match(/Serial\.begin\((\d+)\)/) || [])[1]);
const bPonte = Number((srv.match(/opt\('baud',\s*(\d+)\)/) || [])[1]);
check('ANTENA-SOLO', bAntena === bPonte, `USB: antena (ground_ttc) a ${bAntena} × ponte do ground_ui a ${bPonte}`);
console.log(`@@M\tsolo_tamanhos\t${1 + proto.TELEMETRY_SIZE}\t${proto.PLANE_SIZE}\t${proto.THERMAL_SIZE ? 1 + proto.THERMAL_SIZE : '?'}\t${proto.AZIMUTH_LEN ? 1 + proto.AZIMUTH_LEN : '?'}`);

// ---- uplink
let encOk = true;
for (let m = 0; m <= 0x0f; m++) {
  const b = proto.encodeCommand(m);
  if (b.length !== 1 || b[0] !== m) encOk = false;
}
check('TTC-OBC', encOk, 'solo codifica os 16 telecomandos 0x00-0x0F como 1 byte igual à máscara');
const obcBits = {};
for (const [, nome, v] of fs.readFileSync(customTypes, 'utf8').matchAll(/TC_BIT_(\w+)\s*=\s*0x([0-9A-Fa-f]+)/g)) {
  obcBits[nome.toLowerCase()] = parseInt(v, 16);
}
const typesTs = fs.readFileSync(path.join(ui, 'src', 'types.ts'), 'utf8');
for (const [, bit, key] of typesTs.matchAll(/\{\s*bit:\s*(\d+),\s*key:\s*'(\w+)'/g)) {
  const ok = obcBits[key] === 1 << Number(bit);
  check('TTC-OBC', ok, `botão "${key}" do solo = bit ${bit}; OBC TC_BIT_${key.toUpperCase()} = 0x${(obcBits[key] ?? 0).toString(16).padStart(2, '0')}`);
}
process.exit(falhas ? 1 : 0);
