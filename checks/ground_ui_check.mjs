// O TT&C de solo (ground_ttc.ino) entrega à USB cada mensagem RDT sem alteração, ou seja,
// exatamente os quadros que o OBC montou. Este teste passa os quadros REAIS do OBC
// (gravados por e2e com FRAMES_DIR) pelo StreamParser do ground_ui e confere se ele os entende.
// Uso: node ground_ui_check.mjs <pasta TTC-Hermes/ground_ui> <pasta com T.bin P.bin H.bin Z.bin>
import fs from 'node:fs';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const [ui, dir] = process.argv.slice(2);
const proto = await import(pathToFileURL(path.join(ui, 'bridge', 'protocol.mjs')).href);
let falhas = 0;
const check = (ok, msg) => { console.log(`  ${ok ? 'ok   ' : 'FALHA'} ${msg}`); if (!ok) falhas++; };

const quadros = ['T', 'P', 'H', 'Z'].map((k) => [k, fs.readFileSync(path.join(dir, `${k}.bin`))]);
console.log(`ground_ui espera: 'T' = 1+${proto.TELEMETRY_SIZE} B, avião = ${proto.PLANE_SIZE} B`);
for (const [k, q] of quadros) {
  const p = new proto.StreamParser();
  const ev = p.push(new Uint8Array(q), 0).filter((e) => e.kind !== 'noise');
  const esperado = { T: 'telemetry', P: 'payload', H: 'thermal', Z: 'azimuth' }[k];
  const viu = ev.map((e) => e.kind).join(',') || 'nada';
  check(ev.length === 1 && (ev[0].kind === esperado || (k === 'T' && ev[0].kind === 'telemetry')),
        `quadro '${k}' do OBC (${q.length} B) -> ground_ui viu: ${viu}`);
}
process.exit(falhas ? 1 : 0);
