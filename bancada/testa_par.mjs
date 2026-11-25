#!/usr/bin/env node
// Teste de bancada de um par OBC + subsistema, com o OBC ligado ao PC pela variante monitor do firmware
// (--monitor-usb na PCB, --monitor no Nucleo). O script manda os telecomandos pelo monitor, confere o que o OBC
// imprime e só para quando precisa de você (soltar um fio, ler o multímetro). Passos e critérios: PLANO_TESTES.md.
//
//   node bancada/testa_par.mjs --listar                        # portas seriais (COMx no WSL, /dev/tty* no Linux)
//   node bancada/testa_par.mjs adcs --obc COM7                 # OBC + ADCS          (WSL)
//   node bancada/testa_par.mjs adcs --obc /dev/ttyACM0         # o mesmo              (Linux nativo)
//   node bancada/testa_par.mjs pld  --obc COM7                 # OBC + PLD (Raspberry Pi)
//   node bancada/testa_par.mjs eps  --obc COM7                 # OBC + EPS (I2C)
//   node bancada/testa_par.mjs ttc  --obc COM7 --solo COM8     # OBC + TT&C (satélite + antena de solo, ou wired_ground)
//   node bancada/testa_par.mjs adcs --sim                      # ensaio sem hardware (OBC e subsistemas simulados)
//
// Ambiente detectado sozinho (só precisa do Node, sem npm install):
//   - WSL: COMx abre por uma ponte PowerShell (bancada/relay.ps1), porque o WSL não enxerga portas COM;
//   - Linux nativo: /dev/ttyACM*, /dev/ttyUSB* abrem direto (stty + leitura não bloqueante). No WSL com a USB
//     repassada pelo usbipd, /dev/tty* também funciona direto.
// Log em bancada/logs/.
import { spawn, execFileSync } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import readline from 'node:readline';
import tty from 'node:tty';
import { fileURLToPath } from 'node:url';
import { StreamParser, encodeCommand } from '../TTC-Hermes/ground_ui/bridge/protocol.mjs';

const AQUI = path.dirname(fileURLToPath(import.meta.url));
const argv = process.argv.slice(2);
const opt = (k, d = null) => { const i = argv.indexOf(`--${k}`); return i >= 0 && argv[i + 1] && !argv[i + 1].startsWith('--') ? argv[i + 1] : d; };
const flag = (k) => argv.includes(`--${k}`);
const PAR = argv.find((a) => !a.startsWith('--') && ![opt('obc'), opt('solo'), opt('ambiente')].includes(a));
const SIM = flag('sim');
const ESCALA = Number(process.env.BANCADA_ESCALA) || (SIM ? 0.05 : 1);   // no ensaio simulado tudo corre 20x mais rápido
const ms = (x) => Math.max(1, Math.round(x * ESCALA));
const dorme = (x) => new Promise((r) => setTimeout(r, ms(x)));

// ----------------------------------------------------------------------------------------------- ambiente
function detectaAmbiente() {
  if (opt('ambiente')) return opt('ambiente');
  if (process.platform !== 'linux') return process.platform;
  if (process.env.WSL_DISTRO_NAME || process.env.WSL_INTEROP) return 'wsl';
  try { if (/microsoft/i.test(fs.readFileSync('/proc/version', 'utf8'))) return 'wsl'; } catch {}
  return 'linux';
}
const AMBIENTE = detectaAmbiente();
const ehCom = (p) => /^COM\d+$/i.test(p ?? '');
const devPath = (p) => (p && !ehCom(p) && !p.startsWith('/') ? `/dev/${p}` : p);   // "ttyACM0" -> "/dev/ttyACM0"

/** Confere a porta pedida contra o ambiente; devolve uma mensagem de erro ou null. */
function confereNome(p, papel) {
  if (ehCom(p) && AMBIENTE !== 'wsl') return `--${papel} ${p}: nomes COMx só existem no Windows/WSL. No Linux use /dev/ttyACM0, /dev/ttyUSB0... (--listar)`;
  if (!ehCom(p) && AMBIENTE === 'wsl' && !fs.existsSync(devPath(p))) return `--${papel} ${p}: no WSL use o nome do Windows (COM7), ou repasse a USB com o usbipd (--listar)`;
  return null;
}

// ----------------------------------------------------------------------------------------------- portas COM
function winPath(p) { return execFileSync('wslpath', ['-w', p]).toString().trim(); }

function listarLinux() {
  const porId = '/dev/serial/by-id';
  const nomes = fs.existsSync(porId) ? fs.readdirSync(porId) : [];
  if (nomes.length) for (const n of nomes) console.log(`${fs.realpathSync(path.join(porId, n)).padEnd(14)} ${n}`);
  else {
    const devs = fs.readdirSync('/dev').filter((d) => /^tty(ACM|USB)\d+$/.test(d));
    console.log(devs.length ? devs.map((d) => `/dev/${d}`).join('\n') : 'nenhuma /dev/ttyACM* ou /dev/ttyUSB*');
  }
  console.log('\nOBC na PCB: "STMicroelectronics..Virtual_ComPort" (ttyACM); Nucleo: "STMicroelectronics_STM32_STLink" (ttyACM);');
  console.log('ESP32: "Silicon_Labs_CP210x" ou "1a86_USB_Serial" (ttyUSB). Sem permissão: sudo usermod -aG dialout $USER e entre de novo.');
}

function listar() {
  console.log(`ambiente: ${AMBIENTE}\n`);
  if (AMBIENTE !== 'wsl') return listarLinux();
  const ps = `Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -match '\\(COM\\d+\\)' } | ForEach-Object { $_.Name }`;
  try {
    const out = execFileSync('powershell.exe', ['-NoProfile', '-Command', ps]).toString().trim();
    console.log(out || 'nenhuma porta COM encontrada');
    console.log('\nOBC na PCB: "Dispositivo Serial USB" / "STMicroelectronics Virtual COM Port"; Nucleo: "STMicroelectronics STLink Virtual COM Port";');
    console.log('ESP32: "Silicon Labs CP210x" ou "USB-SERIAL CH340".');
  } catch (e) { console.log('não consegui listar pelo PowerShell:', e.message); }
  if (fs.readdirSync('/dev').some((d) => /^tty(ACM|USB)\d+$/.test(d))) { console.log('\nrepassadas pelo usbipd (abrem direto):'); listarLinux(); }
}

/** Porta serial do Linux (ou do WSL com usbipd): stty em modo cru e leitura não bloqueante pelo tty do Node.
 *  Se o dispositivo sumir (reset da USB do OBC), reabre sozinho a cada 1 s. Abrir já liga o DTR. */
class PortaLinux {
  constructor({ dev, baud, nome }) {
    Object.assign(this, { dev: devPath(dev), baud, nome });
    this.fd = null; this.fechando = false; this.aoReceber = () => {}; this.avisou = false;
  }
  async abre() {
    if (!fs.existsSync(this.dev)) throw new Error(`${this.dev} não existe (use --listar)`);
    try { fs.accessSync(this.dev, fs.constants.R_OK | fs.constants.W_OK); }
    catch { throw new Error(`sem permissão em ${this.dev}: sudo usermod -aG dialout $USER e entre de novo na sessão`); }
    this.conecta();
    for (let i = 0; i < 50 && this.fd === null; i++) await new Promise((r) => setTimeout(r, 100));
    if (this.fd === null) throw new Error(`${this.dev} não abriu (outro programa usando?)`);
  }
  conecta() {
    if (this.fechando) return;
    try {
      execFileSync('stty', ['-F', this.dev, String(this.baud), 'raw', '-echo', 'cs8', '-cstopb', '-parenb', '-crtscts', '-ixon', '-ixoff', 'clocal', 'cread'], { stdio: 'ignore' });
      const fd = fs.openSync(this.dev, fs.constants.O_RDWR | fs.constants.O_NOCTTY | fs.constants.O_NONBLOCK);
      const rs = new tty.ReadStream(fd);
      rs.on('data', (d) => this.aoReceber(d));
      const caiu = () => {
        if (this.fd !== fd || this.fechando) return;
        this.fd = null; try { rs.destroy(); } catch {}
        registra(`# ${this.dev} caiu; reabrindo`);
        setTimeout(() => this.conecta(), 1000);
      };
      rs.on('error', caiu); rs.on('end', caiu); rs.on('close', caiu);
      this.fd = fd; this.rs = rs;
      registra(`# ${this.dev} aberta a ${this.baud}`);
    } catch { setTimeout(() => this.conecta(), 1000); }   // ainda não voltou (USB enumerando)
  }
  escreve(b) {
    if (this.fd === null) { if (!this.avisou) registra(`# ${this.dev} fechada: comando descartado`); this.avisou = true; return false; }
    try { fs.writeSync(this.fd, Buffer.from(b)); this.avisou = false; return true; } catch { return false; }
  }
  fecha() { this.fechando = true; try { this.rs?.destroy(); } catch {} }
}

function abrePorta({ com, baud, dtr, tcp, nome }) {
  return ehCom(com) ? new Porta({ com, baud, dtr, tcp, nome }) : new PortaLinux({ dev: com, baud, nome });
}

/** Porta COM do Windows vista do WSL: servidor TCP local + relay.ps1, reaberto sozinho quando a porta some. */
class Porta {
  constructor({ com, baud, dtr, tcp, nome }) {
    Object.assign(this, { com, baud, dtr, tcp, nome });
    this.sock = null; this.fechando = false; this.aoReceber = () => {}; this.avisou = false;
  }
  async abre() {
    this.srv = net.createServer((s) => {
      s.setNoDelay(true);
      this.sock = s;
      s.on('data', (d) => this.aoReceber(d));
      s.on('close', () => { if (this.sock === s) this.sock = null; });
      s.on('error', () => {});
    });
    await new Promise((r) => this.srv.listen(this.tcp, '127.0.0.1', r));
    if (!flag('sem-ponte')) this.ponte();
    else console.log(`[${this.nome}] rode: powershell -ExecutionPolicy Bypass -File bancada\\relay.ps1 -Port ${this.com} -Baud ${this.baud} -TcpPort ${this.tcp} -Dtr ${this.dtr ? 1 : 0}`);
    for (let i = 0; i < 100 && !this.sock; i++) await new Promise((r) => setTimeout(r, 100));
    if (!this.sock) throw new Error(`${this.com} não abriu (porta certa? outro programa usando?)`);
  }
  ponte() {
    const ps1 = winPath(path.join(AQUI, 'relay.ps1'));
    const p = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ps1, '-Port', this.com,
      '-Baud', String(this.baud), '-TcpPort', String(this.tcp), '-Dtr', this.dtr ? '1' : '0'], { stdio: ['ignore', 'pipe', 'pipe'] });
    const log = (b) => { for (const l of b.toString().split(/\r?\n/)) if (l.trim()) registra(`# ${l.trim()}`); };
    p.stdout.on('data', log); p.stderr.on('data', log);
    p.on('exit', () => { if (!this.fechando) setTimeout(() => this.ponte(), 1000); });   // reset da USB do OBC
    this.proc = p;
  }
  escreve(b) {
    if (!this.sock) { if (!this.avisou) registra(`# ${this.com} fechada: comando descartado`); this.avisou = true; return false; }
    this.avisou = false; this.sock.write(Buffer.from(b)); return true;
  }
  fecha() { this.fechando = true; try { this.sock?.destroy(); } catch {} try { this.proc?.kill(); } catch {} this.srv?.close(); }
}

// ----------------------------------------------------------------------------------------------- log
fs.mkdirSync(path.join(AQUI, 'logs'), { recursive: true });
const t0 = Date.now();
const carimbo = new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-');
const LOG = path.join(AQUI, 'logs', `${carimbo}_${PAR ?? 'x'}${SIM ? '_sim' : ''}.log`);
const logf = fs.createWriteStream(LOG);
const seg = () => ((Date.now() - t0) / 1000).toFixed(1).padStart(7);
function registra(s) { logf.write(`${seg()} ${s}\n`); if (flag('verboso')) console.log(`        ${s}`); }

// ----------------------------------------------------------------------------------------------- OBC (texto)
class Obc {
  constructor(porta) {
    this.porta = porta; this.linhas = []; this.marcaIdx = 0; this.resto = '';
    porta.aoReceber = (d) => {
      this.resto += d.toString('latin1');
      const partes = this.resto.split(/\r?\n/);
      this.resto = partes.pop();
      for (const l of partes) if (l.trim()) { this.linhas.push({ t: Date.now(), l }); registra(`OBC  ${l}`); }
    };
  }
  marca() { this.marcaIdx = this.linhas.length; return this.marcaIdx; }
  manda(c) { this.marca(); registra(`PC>OBC '${c}'`); this.porta.escreve(Buffer.from(c)); }
  achaDesde(re, desde) { for (let i = desde; i < this.linhas.length; i++) { const m = this.linhas[i].l.match(re); if (m) return { m, i, t: this.linhas[i].t }; } return null; }
  /** Espera uma linha que case com `re` desde a última marca (ou `desde`). Devolve o match ou null. */
  async espera(re, tempo, desde = this.marcaIdx) {
    const fim = Date.now() + ms(tempo);
    for (;;) { const a = this.achaDesde(re, desde); if (a) return a.m; if (Date.now() > fim) return null; await new Promise((r) => setTimeout(r, 20)); }
  }
  /** true se nenhuma linha casar com `re` durante `tempo`, a partir de agora. */
  async ausencia(re, tempo) { const d = this.linhas.length; await dorme(tempo); return !this.achaDesde(re, d); }
  todas(re, desde = this.marcaIdx) { return this.linhas.slice(desde).map((x) => x.l.match(re)).filter(Boolean); }
}

const RE_TM = /tm (\d\d):(\d\d):(\d\d) bat1=(\d+)mV\/(\d+)% bat2=(\d+)mV\/(\d+)% 13v8=(-?[\d.]+)V\/(-?[\d.]+)A 5v=(-?[\d.]+)V\/(-?[\d.]+)A chg1=([0-9A-F]{2})\/([0-9A-F]{2}) chg2=([0-9A-F]{2})\/([0-9A-F]{2}) tbat=(-?[\d.]+)C test=(-?[\d.]+)C deploy=(\d) az=(\S+)/;
function tm(m) {
  return { hms: `${m[1]}:${m[2]}:${m[3]}`, bat1: +m[4], soc1: +m[5], bat2: +m[6], soc2: +m[7], v13: +m[8], i13: +m[9], v5: +m[10], i5: +m[11],
    st1: m[12], fl1: m[13], st2: m[14], fl2: m[15], tbat: +m[16], test: +m[17], deploy: +m[18], az: m[19] };
}

// ----------------------------------------------------------------------------------------------- antena de solo
class Solo {
  constructor(porta) {
    this.porta = porta; this.ev = []; this.parser = new StreamParser();
    porta.aoReceber = (d) => {
      for (const e of this.parser.push(new Uint8Array(d))) {
        if (e.kind === 'console') continue;
        this.ev.push({ t: Date.now(), ...e });
        registra(`SOLO ${e.kind}${e.kind === 'ack' ? ` cmd=${e.cmd} status=${e.status}` : ''}${e.kind === 'telemetry' ? ` ${hmsT(e.data)} bat1=${e.data.tensao_bateria_1}` : ''}`);
      }
    };
  }
  manda(cmd) { registra(`PC>SOLO 0x${cmd.toString(16).padStart(2, '0')}`); const d = this.ev.length; this.porta.escreve(encodeCommand(cmd)); return d; }
  async espera(pred, tempo, desde) {
    const fim = Date.now() + ms(tempo);
    for (;;) { const e = this.ev.slice(desde).find(pred); if (e) return e; if (Date.now() > fim) return null; await new Promise((r) => setTimeout(r, 20)); }
  }
}
const hmsT = (d) => [d.hora, d.minuto, d.segundo].map((x) => String(x).padStart(2, '0')).join(':');

// ----------------------------------------------------------------------------------------------- interação
const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
const ask = (q) => new Promise((r) => rl.question(q, r));
let sim = null;   // simulador (--sim) recebe as ações pedidas ao operador
async function acao(id, texto) {
  console.log(`\n  >>> ${texto}`);
  registra(`ACAO ${id}: ${texto}`);
  if (SIM) { sim.acao(id); console.log('      (simulado)'); return; }
  await ask('      Enter quando estiver feito... ');
}
async function confirma(texto, simResposta = true) {
  if (SIM) { console.log(`\n  ??? ${texto} (simulado: ${simResposta ? 's' : 'n'})`); return simResposta; }
  for (;;) { const r = (await ask(`\n  ??? ${texto} [s/n] `)).trim().toLowerCase(); if (r === 's' || r === 'n') return r === 's'; }
}

// ----------------------------------------------------------------------------------------------- resultados
const res = [];
function passo(id, ok, txt, dica) {
  const tag = ok === true ? 'OK   ' : ok === false ? 'FALHA' : 'N.A. ';
  res.push({ id, ok, txt, dica });
  console.log(`${id.padEnd(7)} ${tag} ${txt}`);
  if (ok === false && dica) console.log(`        → ${dica}`);
  registra(`RESULTADO ${id} ${tag} ${txt}${dica ? ` | ${dica}` : ''}`);
}
const titulo = (s) => console.log(`\n== ${s}`);

// ----------------------------------------------------------------------------------------------- comum
async function conexao(obc) {
  titulo('Conexão com o OBC');
  const viva = await obc.espera(/\S/, 15000, 0);
  if (!viva) {
    passo('P0-01', false, 'nada chegou do OBC em 15 s',
      'porta errada (use --listar); firmware não é monitor/monitor-usb; na PCB, a USB enumera só depois do boot');
    return false;
  }
  passo('P0-01', true, 'OBC imprimindo');
  obc.manda('0');
  const rx = await obc.espera(/rx tc=0x00/, 3000);
  passo('P0-02', !!rx, rx ? 'comando digitado chegou à máquina de estados (rx tc=0x00)' : 'o OBC não registrou o comando 0',
    'gravar a variante --monitor-usb (PCB) ou --monitor (Nucleo); a de bancada/voo não aceita comandos pelo PC');
  return !!rx;
}

// ----------------------------------------------------------------------------------------------- pares
const PARES = {
  // ------------------------------------------------------------------ OBC + ADCS (UART 9600)
  async adcs({ obc }) {
    await acao('aviso-roda', 'Detumbling liga a roda de reação: deixe o ESCON sem alimentação ou a roda presa com segurança.');
    titulo('ADCS → OBC: estado a cada 2 s');
    obc.manda('0');
    let est = await obc.espera(/adcs est det=0 busca=0 falha=(\d)/, 9000);
    const mudo = obc.achaDesde(/adcs sem resposta/, obc.marcaIdx);
    passo('P2-01', !!est, est ? `ADCS respondendo (est det=0 busca=0 falha=${est[1]})` : 'nenhum estado do ADCS em 9 s',
      mudo ? 'o OBC acusa "adcs sem resposta": fio Nano D11 → OBC RX, GND comum, baud 9600, Nano ligado' : 'confira os fios e se o firmware do ADCS é o da main');
    if (!est) return;

    titulo('Detumbling');
    obc.manda('4');
    const a = await obc.espera(/rx accepted: detumbling ON/, 3000), b = await obc.espera(/adcs tx 1/, 3000);
    est = await obc.espera(/adcs est det=1/, 4000);
    const div = obc.achaDesde(/adcs divergente/, obc.marcaIdx);
    passo('P2-02', !!(a && b && est), a && b && est ? 'OBC mandou o comando 1 e o ADCS confirmou det=1' : `faltou: ${!a ? 'rx accepted ' : ''}${!b ? 'adcs tx 1 ' : ''}${!est ? 'confirmação det=1' : ''}`,
      div ? 'o ADCS não entrou em detumbling: sem MPU ou giroscópio com erro (o Nano recusa). Veja o console USB do Nano' : 'fio OBC TX → Nano D12');
    obc.manda('0');
    const c = await obc.espera(/adcs tx 2/, 3000); est = await obc.espera(/adcs est det=0/, 4000);
    passo('P2-03', !!(c && est), c && est ? 'comando 2: detumbling encerrado e confirmado' : 'o ADCS não confirmou o fim do detumbling');

    titulo('Apontamento (azimute)');
    obc.manda('8');
    const d = await obc.espera(/adcs tx 3/, 3000); est = await obc.espera(/adcs est det=0 busca=1/, 4000);
    passo('P2-04', !!(d && est), d && est ? 'comando 3: busca de azimute ativa e confirmada' : 'o ADCS não confirmou a busca');
    const az = await obc.espera(/adcs az=(\d{3}\.\d)/, 40000);
    passo('P2-05', !!az, az ? `azimute chegando (${az[1]}°)` : 'nenhum azimute em 40 s', 'luz insuficiente nos LDRs, ou a busca não terminou; veja "?" no console do Nano');
    if (az) {
      const t = await obc.espera(RE_TM, 15000, obc.linhas.length);
      passo('P2-06', !!t && /^\d{3}\.\d$/.test(t[19]), t ? `telemetria leva o azimute (az=${t[19]})` : 'nenhuma telemetria em 15 s');
      await acao('luz', 'Mova a luz (lanterna) para outro lado dos LDRs e mantenha por uns 5 s.');
      const desde = obc.linhas.length; await dorme(6000);
      const vals = obc.todas(/adcs az=(\d{3}\.\d)/, desde).map((m) => +m[1]);
      const ok = vals.length > 0 && (await confirma(`Azimutes recebidos: ${vals.length ? `${Math.min(...vals)}° a ${Math.max(...vals)}°` : 'nenhum'}. O azimute acompanhou a luz?`));
      passo('P2-07', ok, `${vals.length} azimutes em 6 s${vals.length ? ` (${Math.min(...vals)}–${Math.max(...vals)}°)` : ''}`);
    }
    obc.manda('0');
    const e = await obc.espera(/adcs tx 4/, 3000); await dorme(1500);
    const parou = await obc.ausencia(/adcs az=/, 3000);
    passo('P2-08', !!e && parou, e && parou ? 'comando 4: azimutes pararam' : 'os azimutes continuaram depois do comando 4');

    titulo('Prioridade (detumbling + apontamento)');
    obc.manda('c');
    est = await obc.espera(/adcs est det=1 busca=0/, 5000);
    passo('P2-09', !!est, est ? "'c' (bits 4+8) liga só o detumbling" : 'estado diferente de det=1 busca=0');
    obc.manda('0'); await obc.espera(/adcs est det=0/, 4000);

    titulo('Recuperação quando o ADCS para de responder');
    await acao('adcs-solta', 'Solte o fio Nano → OBC (TX do Nano, D11).');
    obc.marca();
    const s1 = await obc.espera(/adcs sem resposta/, 12000);
    const r1 = s1 && (await obc.espera(/adcs reinicia #(\d+)/, 70000));
    passo('P2-10', !!r1, r1 ? `OBC detectou e mandou reiniciar o ADCS (reinício #${r1[1]})` : s1 ? 'detectou, mas não reiniciou em 70 s' : 'o OBC não acusou a falta de resposta');
    await acao('adcs-volta', 'Recoloque o fio.');
    obc.marca();
    const v = await obc.espera(/adcs ok de novo|adcs est det=0 busca=0 falha=0/, 25000);
    passo('P2-11', !!v, v ? 'ADCS de volta' : 'o ADCS não voltou a responder em 25 s');
  },

  // ------------------------------------------------------------------ OBC + PLD (UART 115200)
  async pld({ obc }) {
    titulo('PLD → OBC: blocos e trailer térmico');
    obc.manda('0');
    const t = await obc.espera(/tcs t=(-?\d+),(-?\d+),(-?\d+),(-?\d+) .*valido=(\d)/, 15000);
    passo('P3-01', t ? t[5] === '1' : false, t ? `trailer térmico chegando (sondas ${[1, 2, 3, 4].map((i) => (t[i] / 100).toFixed(1)).join(', ')} °C, válido=${t[5]})` : 'nenhum bloco do Pi em 15 s',
      t ? 'o TCS do Pi marcou a leitura como inválida (sondas?)' : 'fio Pi pino 8 → OBC RX (PB11), GND, baud 115200, serviço hermes-simples rodando');

    titulo('Missão');
    obc.manda('1');
    const a = await obc.espera(/rx accepted: mission ON/, 3000), b = await obc.espera(/pld ligar/, 3000);
    const bl = await obc.espera(/pld bloco \d+: (\d+) avioes, (\d+) vazios, (\d+) descartados/, 45000);
    passo('P3-02', !!(a && b && bl), bl ? `missão ligada: bloco com ${bl[1]} aviões (${bl[3]} descartados)` : `${b ? 'OBC mandou LIGAR' : 'OBC não mandou LIGAR'}, mas nenhum bloco de missão em 45 s`,
      'fio OBC TX (PB10) → Pi pino 10; o dump1090 leva até 15 s; SDR no Pi');
    const p = bl && (await obc.espera(/ttc tx P n=(\d+) \((\d+) B\)/, 10000));
    if (bl) passo('P3-03', !!p && +p[2] === 2 + 28 * +p[1], p ? `quadro P ao TT&C: ${p[1]} aviões, ${p[2]} B` : 'nenhum quadro P enviado ao TT&C');
    if (bl && +bl[1] > 0) passo('P3-04', await confirma(`O OBC viu ${bl[1]} aviões. Parece com o que o Pi mostra (/run/dump1090-fa/aircraft.json)?`), 'contagem de aviões conferida com o Pi');

    titulo('Fim da missão');
    obc.manda('0');
    const c = await obc.espera(/pld desligar/, 3000); await dorme(6000);
    const desde = obc.linhas.length; await dorme(12000);
    const semBloco = !obc.achaDesde(/pld bloco/, desde), comTcs = !!obc.achaDesde(/tcs t=/, desde);
    passo('P3-05', !!c && semBloco, c && semBloco ? `DESLIGAR enviado e os blocos de missão pararam${comTcs ? ' (o térmico continua)' : ''}` : 'blocos de missão continuaram depois do DESLIGAR');

    titulo('Perda do enlace');
    obc.manda('1'); await obc.espera(/pld bloco/, 45000);
    await acao('pld-solta', 'Solte o fio Pi → OBC (pino 8 do Pi).');
    obc.marca();
    const s = await obc.espera(/pld sem dados/, 35000);
    passo('P3-06', !!s, s ? 'OBC acusou a falta de dados' : 'o OBC não acusou em 35 s');
    await acao('pld-volta', 'Recoloque o fio.');
    obc.marca();
    const v = await obc.espera(/pld bloco/, 40000);
    passo('P3-07', !!v, v ? 'blocos voltaram' : 'os blocos não voltaram em 40 s');
    obc.manda('0');
  },

  // ------------------------------------------------------------------ OBC + EPS (I2C)
  async eps({ obc }) {
    titulo('Detecção no boot');
    await acao('reset', 'Aperte o RESET do OBC (na PCB a porta COM cai e volta sozinha).');
    obc.marca();
    const r = await obc.espera(/main ready/, 40000), e = await obc.espera(/eps presentes=0x([0-9A-F]{2})/, 40000);
    if (!e) { passo('P1-01', false, r ? 'OBC reiniciou, mas não imprimiu "eps presentes"' : 'o OBC não voltou em 40 s'); return; }
    const bits = parseInt(e[1], 16), nomes = ['MUX 0x70', 'MP2733 bat1', 'MP2733 bat2', 'MAX17048 bat1', 'MAX17048 bat2', 'INA3221 0x40', 'INA3221 0x41'];
    const faltam = nomes.filter((_, i) => !(bits & (1 << i)));
    passo('P1-01', bits === 0x7f, bits === 0x7f ? 'todos os 7 chips da EPS responderam' : `não responderam: ${faltam.join(', ')}`,
      bits === 0 ? 'nada atrás do MUX: alimentação da EPS, SDA/SCL, pull-ups em 3,3 V' : 'canal do MUX: bat1 = 0, bat2 = 1, INA 0x40 = 2, INA 0x41 = 3');

    titulo('Valores (compare com o multímetro)');
    let m = await obc.espera(RE_TM, 15000, obc.linhas.length);
    if (!m) { passo('P1-02', false, 'nenhuma telemetria em 15 s'); return; }
    let x = tm(m);
    console.log(`        bat1 ${x.bat1} mV ${x.soc1}% | bat2 ${x.bat2} mV ${x.soc2}% | 13v8 ${x.v13} V ${x.i13} A | 5v ${x.v5} V ${x.i5} A | chg1 ${x.st1}/${x.fl1} chg2 ${x.st2}/${x.fl2}`);
    passo('P1-02', await confirma(`Baterias: bat1 = ${(x.bat1 / 1000).toFixed(3)} V, bat2 = ${(x.bat2 / 1000).toFixed(3)} V. Batem com o multímetro (±0,05 V)?`), 'tensão das baterias (MAX17048)');
    const barr = await confirma(`Barramentos: 13v8 = ${x.v13} V, 5v = ${x.v5} V. Batem com o multímetro (±0,1 V)?`);
    let dica = null;
    if (!barr && (await confirma('Os dois estão trocados (13v8 mostra ~5 V e 5v mostra ~13,8 V)?'))) dica = 'trocar INA3221_CHAN_1/CHAN_2 em eps_ler() (OBC/.../Core/Src/eps.c)';
    passo('P1-03', barr, 'tensão dos barramentos (INA3221 0x40)', dica ?? 'canal do INA errado ou divisor da placa');
    passo('P1-04', await confirma(`Correntes: 13v8 = ${x.i13} A, 5v = ${x.i5} A. Batem com a fonte/multímetro (±10 %)?`), 'corrente dos barramentos (INA3221 0x41)',
      'o driver supõe shunt de 0,1 Ω: outro valor muda a escala na mesma proporção; sinal invertido = shunt ao contrário');

    titulo('Carregadores');
    const antes = x;
    await acao('carga', 'Conecte a fonte de carga (ou desconecte, se já estava conectada).');
    const desde = obc.linhas.length;
    await obc.espera(RE_TM, 15000, desde); m = await obc.espera(RE_TM, 15000, obc.linhas.length);
    if (m) {
      x = tm(m);
      const mudou = x.st1 !== antes.st1 || x.st2 !== antes.st2;
      passo('P1-05', mudou, `STATUS do MP2733: chg1 ${antes.st1}→${x.st1}, chg2 ${antes.st2}→${x.st2}`, 'o carregador não viu a fonte: conector de entrada, MP2733 sem alimentação');
      passo('P1-06', x.fl1 === '00' && x.fl2 === '00', `FAULT: chg1 ${x.fl1}, chg2 ${x.fl2}`, 'bit de falha ligado: ver a tabela de FAULT (reg 0x0D) do MP2733');
    } else passo('P1-05', false, 'nenhuma telemetria depois de mexer na fonte');

    titulo('I2C da EPS solto (o OBC não pode travar)');
    await acao('i2c-solta', 'Solte SDA/SCL da EPS (só da EPS; BME280 e DS3231 continuam).');
    obc.marca();
    const t1 = await obc.espera(RE_TM, 15000), _ = t1 && (await dorme(100)), t2 = t1 && (await obc.espera(RE_TM, 15000, obc.linhas.length));
    const reset = obc.achaDesde(/main ready/, obc.marcaIdx);
    passo('P1-07', !!(t1 && t2) && !reset, t1 && t2 && !reset ? 'telemetria continuou (o OBC não travou nem reiniciou)' : reset ? 'o OBC reiniciou' : 'a telemetria parou');
    await acao('i2c-volta', 'Recoloque SDA/SCL da EPS.');
    obc.marca();
    await obc.espera(RE_TM, 15000); m = await obc.espera(RE_TM, 15000, obc.linhas.length);
    passo('P1-08', !!m && tm(m).bat1 > 0, m ? `EPS de volta (bat1 = ${tm(m).bat1} mV)` : 'nenhuma telemetria', 'o OBC tenta achar de novo o que sumiu a cada leitura; se não voltar, resete');
    console.log('\n        Teste longo (P1-06 do plano): deixe 10 min com a fonte de carga e meça se a corrente de carga fica ≤ 1,0 A.');
  },

  // ------------------------------------------------------------------ OBC + TT&C (satélite + solo)
  async ttc({ obc, solo }) {
    titulo('Telemetria OBC → TT&C → solo');
    const tmL = await obc.espera(RE_TM, 15000, obc.linhas.length);
    const T = tmL && (await solo.espera((e) => e.kind === 'telemetry' && hmsT(e.data) === tm(tmL).hms, 20000, 0));
    if (!T) {
      const outra = solo.ev.find((e) => e.kind === 'telemetry');
      passo('P4-01', false, tmL ? 'a telemetria do OBC não chegou ao solo em 20 s' : 'o OBC não imprimiu telemetria',
        outra ? 'chegou telemetria, mas com outra hora: confira se é o mesmo OBC' : 'fio OBC TX (PA9) → ESP32 GPIO25 (satélite) ou GPIO16 (wired_ground); GND; rádio (P5 do plano)');
    } else {
      const x = tm(tmL), d = T.data, perto = (a, b) => Math.abs(a - b) < 0.006;
      const iguais = d.tensao_bateria_1 === x.bat1 && d.carga_bateria_1 === x.soc1 && perto(d.tensao_13v8, x.v13) && perto(d.corrente_5v, x.i5) && d.deploy_antena === x.deploy;
      passo('P4-01', iguais, `telemetria das ${x.hms} chegou ao solo em ${((T.t - obc.linhas.find((l) => l.l.includes(`tm ${x.hms}`)).t) / 1000).toFixed(1)} s${iguais ? ', valores iguais' : ', VALORES DIFERENTES'}`,
        'struct Telemetry_t diferente entre OBC e TT&C: rode ./checks/run_all.sh obc-ttc');
    }

    titulo('Telecomando solo → TT&C → OBC');
    for (const [id, cmd, re] of [['P4-02', 1, /rx accepted: mission ON/], ['P4-03', 0, /rx accepted: mission OFF/]]) {
      obc.marca();
      const d = solo.manda(cmd), ini = Date.now();
      const ack = await solo.espera((e) => e.kind === 'ack' && e.cmd === cmd, 25000, d);
      const rx = await obc.espera(new RegExp(`rx tc=0x0${cmd}`), 5000), ef = await obc.espera(re, 5000);
      passo(id, !!(ack && ack.status === 0 && rx && ef), `comando 0x0${cmd}: ${ack ? `confirmação ${ack.status === 0 ? 'OK' : 'FALHA'} em ${((ack.t - ini) / 1000).toFixed(1)} s` : 'sem confirmação'}, ${rx ? 'chegou ao OBC' : 'não chegou ao OBC'}`,
        !ack ? 'antena de solo não respondeu (USB, ground_ttc gravado?)' : ack.status !== 0 ? 'o satélite não confirmou: rádio (P5 do plano)' : 'chegou ao TT&C mas não ao OBC: fio ESP32 GPIO26 (ou GPIO17 no wired_ground) → OBC RX (PA10)');
    }

    titulo('Sequência de 10 comandos (sem perda nem duplicata)');
    obc.marca(); const desde = obc.marcaIdx; let oks = 0;
    for (let i = 0; i < 10; i++) {
      const d = solo.manda(0);
      const a = await solo.espera((e) => e.kind === 'ack' && e.cmd === 0, 25000, d);
      if (a?.status === 0) oks++;
    }
    await dorme(2000);
    const n = obc.todas(/rx tc=0x00/, desde).length;
    passo('P4-04', oks === 10 && n === 10, `${oks}/10 confirmações OK, ${n} comandos registrados pelo OBC`, n > oks ? 'duplicatas: bit de sequência do RDT' : 'perdas: rádio ou UART');
  },
};

// ----------------------------------------------------------------------------------------------- principal
async function main() {
  if (flag('listar')) { listar(); process.exit(0); }
  if (!PAR || !PARES[PAR]) {
    console.log('uso: node bancada/testa_par.mjs <adcs|pld|eps|ttc> --obc <porta> [--solo <porta>] [--sim] [--verboso]');
    console.log('     <porta> = COM7 no WSL, /dev/ttyACM0 no Linux');
    console.log('     node bancada/testa_par.mjs --listar');
    process.exit(2);
  }
  if (!SIM && !opt('obc')) { console.log('falta --obc <porta> (use --listar)'); process.exit(2); }
  if (!SIM && PAR === 'ttc' && !opt('solo')) { console.log('o par ttc precisa de --solo <porta> (ESP32 da antena de solo ou wired_ground)'); process.exit(2); }
  for (const papel of ['obc', 'solo']) { const e = !SIM && opt(papel) && confereNome(opt(papel), papel); if (e) { console.log(e); process.exit(2); } }

  let pObc, pSolo;
  if (SIM) {
    const { Simulacao } = await import('./sim_bancada.mjs');
    sim = new Simulacao(PAR, ESCALA);
    pObc = sim.portaObc; pSolo = sim.portaSolo;
  } else {
    pObc = abrePorta({ com: opt('obc'), baud: 115200, dtr: true, tcp: 8790, nome: 'OBC' });
    if (PAR === 'ttc') pSolo = abrePorta({ com: opt('solo'), baud: 115200, dtr: false, tcp: 8791, nome: 'solo' });
  }
  const obc = new Obc(pObc), solo = pSolo ? new Solo(pSolo) : null;
  console.log(`Par OBC + ${PAR.toUpperCase()}${SIM ? ' (simulado)' : ''} | ambiente: ${AMBIENTE} | log: ${LOG}`);
  try {
    await pObc.abre(); if (pSolo) await pSolo.abre();
    if (await conexao(obc)) await PARES[PAR]({ obc, solo });
  } catch (e) { console.log(`\nerro: ${e.message}`); registra(`ERRO ${e.stack}`); }

  const f = res.filter((r) => r.ok === false).length, o = res.filter((r) => r.ok === true).length;
  console.log(`\n${f ? 'REPROVADO' : 'APROVADO'}: ${o} ok, ${f} falha(s) | log: ${LOG}`);
  registra(`FIM ${o} ok ${f} falhas`);
  pObc.fecha(); pSolo?.fecha(); sim?.para(); rl.close();
  logf.end(() => process.exit(f ? 1 : 0));
}
main();
