// Ensaio do testa_par.mjs sem hardware (--sim): imita o que o OBC (variante monitor) imprime, com as mesmas
// mensagens do firmware, e o ADCS, o PLD, a EPS e o TT&C do outro lado. Serve só para conferir o próprio script;
// não testa firmware nenhum. Os tempos do firmware são multiplicados por `escala`.
import { encodeAck, encodeTelemetry } from '../TTC-Hermes/ground_ui/bridge/protocol.mjs';

class PortaSim {
  constructor() { this.aoReceber = () => {}; this.aoEscrever = () => {}; }
  async abre() {}
  escreve(b) { this.aoEscrever(Buffer.from(b)); return true; }
  recebe(b) { setImmediate(() => this.aoReceber(Buffer.from(b))); }
  fecha() {}
}

export class Simulacao {
  constructor(par, escala) {
    this.par = par; this.k = escala; this.t0 = Date.now(); this.timers = [];
    this.portaObc = new PortaSim(); this.portaSolo = par === 'ttc' ? new PortaSim() : null;
    this.s = { mission: false, det: false, point: false, deployed: false, adcsFio: true, pldFio: true, i2c: true, carga: false,
      adcsDet: false, adcsBusca: false, az: 214.3, falhas: 0, semResp: 0, reinicios: 0, bloco: 0, semDados: 0, buscaDesde: 0 };
    // falhas para ensaiar o script: SIM_FALHA=adcs-mudo|pld-mudo|eps-ausente|solo-mudo|canais-trocados
    const falha = process.env.SIM_FALHA ?? '';
    if (falha.includes('adcs-mudo')) this.s.adcsFio = false;
    if (falha.includes('pld-mudo')) this.s.pldFio = false;
    if (falha.includes('eps-ausente')) this.s.i2c = false;
    this.soloMudo = falha.includes('solo-mudo');
    this.eps = { bat1: 3912, soc1: 88, bat2: 3897, soc2: 86, v13: 13.71, i13: 0.42, v5: 5.02, i5: 0.31 };
    this.portaObc.aoEscrever = (b) => { for (const c of b.toString('latin1')) this.digitado(c); };
    if (this.portaSolo) this.portaSolo.aoEscrever = (b) => { if (this.soloMudo) return; for (const cmd of b) this.depois(500, () => { this.portaSolo.recebe(encodeAck(cmd, 0)); this.tc(cmd); }); };
    this.boot();
  }
  ms(x) { return Math.max(1, x * this.k); }
  depois(x, f) { this.timers.push(setTimeout(f, this.ms(x))); }
  cada(x, f) { this.timers.push(setInterval(f, this.ms(x))); }
  para() { for (const t of this.timers) { clearTimeout(t); clearInterval(t); } }
  tick() { return Math.round((Date.now() - this.t0) / this.k); }
  p(s) { this.portaObc.recebe(`[${String(this.tick()).padStart(8, '0')}] ${s}\r\n`); }

  boot() {
    this.p('main ready, mode=0 heap_livre=1840');
    this.p('monitor USB: digite o telecomando em hexa (0-f) nesta porta');
    this.p(this.s.i2c ? 'eps presentes=0x7F mux=1 mp1=1 mp2=1 max1=1 max2=1 ina1=1 ina2=1' : 'eps presentes=0x00 mux=0 mp1=0 mp2=0 max1=0 max2=0 ina1=0 ina2=0');
    if (this.iniciado) return;
    this.iniciado = true;
    this.cada(10000, () => this.telemetria());
    this.cada(2000, () => this.adcs());
    this.cada(1000, () => this.azimute());
    this.cada(5000, () => this.pld());
  }

  digitado(c) {
    const lc = c.toLowerCase();
    const tc = c >= '0' && c <= '9' ? c.charCodeAt(0) - 48 : lc >= 'a' && lc <= 'f' ? lc.charCodeAt(0) - 87 : -1;
    if (tc >= 0) this.tc(tc);
  }

  /** Igual ao handleTelecommand() do OBC (com o log "rx tc" da variante de bancada). */
  tc(tc) {
    const s = this.s;
    this.p(`rx tc=0x${tc.toString(16).toUpperCase().padStart(2, '0')}`);
    if (tc & 2 && !s.deployed) { this.p('rx accepted: deploy'); s.deployed = true; return; }
    const det = !!(tc & 4), point = !!(tc & 8) && !det;
    if (det && !s.det) { s.det = true; this.p('rx accepted: detumbling ON'); this.adcsCmd(1); }
    if (!det && s.det) { s.det = false; this.p('rx accepted: detumbling STOP'); this.adcsCmd(2); }
    if (point && !s.point) { s.point = true; this.p('rx accepted: pointing ON'); this.adcsCmd(3); }
    if (!point && s.point) { s.point = false; this.p('rx accepted: pointing STOP'); this.adcsCmd(4); }
    const mis = !!(tc & 1);
    if (mis && !s.mission) { s.mission = true; s.semDados = 0; this.p('rx accepted: mission ON'); this.p('pld ligar (UART cmd 01, repete a cada 2 s)'); }
    if (!mis && s.mission) { s.mission = false; this.p('rx accepted: mission OFF'); this.p('pld desligar (UART cmd 00 x3)'); }
  }

  adcsCmd(n) {
    const nomes = { 1: 'inicia detumbling', 2: 'encerra detumbling', 3: 'inicia azimute', 4: 'encerra azimute' };
    this.p(`adcs tx ${n} (${nomes[n]})`);
    this.depois(300, () => {
      if (n === 1) this.s.adcsDet = true; if (n === 2) this.s.adcsDet = false;
      if (n === 3) { this.s.adcsBusca = true; this.s.buscaDesde = Date.now(); } if (n === 4) this.s.adcsBusca = false;
      if (this.s.adcsFio) this.p(`adcs est det=${+this.s.adcsDet} busca=${+this.s.adcsBusca} falha=0`);
    });
  }

  adcs() {
    const s = this.s;
    if (s.adcsFio) {
      if (s.falhas) { this.p('adcs ok de novo (zera falhas)'); s.falhas = 0; s.semResp = 0; }
      this.p(`adcs est det=${+s.adcsDet} busca=${+s.adcsBusca} falha=0`);
      return;
    }
    s.semResp += 2;
    if (s.semResp % 6 === 0) {
      s.falhas++;
      this.p(`adcs sem resposta ha ${s.semResp} s (falha ${s.falhas}/5)`);
      if (s.falhas >= 5) { s.reinicios++; this.p(`adcs reinicia #${s.reinicios} (5 falhas): cmd 5`); s.falhas = 0; }
    }
  }

  azimute() {
    const s = this.s;
    if (!s.adcsFio || !s.adcsBusca || Date.now() - s.buscaDesde < this.ms(8000)) return;
    s.az = (s.az + (Math.random() - 0.5) * 0.6 + 360) % 360;
    this.p(`adcs az=${s.az.toFixed(1).padStart(5, '0')}`);
  }

  pld() {
    const s = this.s;
    if (!s.pldFio) {
      if (s.mission) { s.semDados += 5; if (s.semDados === 20) this.p('pld sem dados ha 20 s'); }
      return;
    }
    s.semDados = 0;
    this.p('tcs t=550,610,580,640 duty=0,0 sit=0,0 idade=6 valido=1');
    if (s.mission) { const n = 7; s.bloco++; this.p(`pld bloco ${s.bloco}: ${n} avioes, 12 vazios, 1 descartados`); this.p(`ttc tx P n=${n} (${2 + 28 * n} B)`); }
  }

  telemetria() {
    const s = this.s, e = this.eps, seg = Math.floor(this.tick() / 1000), f = (x) => x.toFixed(2);
    const h = Math.floor(seg / 3600) % 24, mi = Math.floor(seg / 60) % 60, se = seg % 60;
    const st = s.carga ? '48' : '40', az = s.az && s.adcsBusca ? s.az.toFixed(1).padStart(5, '0') : '-';
    this.p(`tm ${[h, mi, se].map((x) => String(x).padStart(2, '0')).join(':')} bat1=${e.bat1}mV/${e.soc1}% bat2=${e.bat2}mV/${e.soc2}% ` +
      `13v8=${f(e.v13)}V/${f(e.i13)}A 5v=${f(e.v5)}V/${f(e.i5)}A chg1=${st}/00 chg2=${st}/00 tbat=5.50C test=23.10C deploy=${+s.deployed} az=${az}`);
    if (this.portaSolo) {
      const q = encodeTelemetry({ hora: h, minuto: mi, segundo: se, dia: 1, mes: 1, ano: 0, tensao_bateria_1: e.bat1, tensao_bateria_2: e.bat2,
        carga_bateria_1: e.soc1, carga_bateria_2: e.soc2, tensao_13v8: e.v13, tensao_5v: e.v5, corrente_13v8: e.i13, corrente_5v: e.i5,
        deploy_antena: +s.deployed, angulo_apontamento: az === '-' ? '' : az });
      this.depois(600, () => this.portaSolo.recebe(q));
    }
  }

  acao(id) {
    const s = this.s;
    if (id === 'adcs-solta') s.adcsFio = false;
    if (id === 'adcs-volta') s.adcsFio = true;
    if (id === 'pld-solta') s.pldFio = false;
    if (id === 'pld-volta') s.pldFio = true;
    if (id === 'i2c-solta') s.i2c = false;
    if (id === 'i2c-volta') s.i2c = true;
    if (id === 'carga') s.carga = !s.carga;
    if (id === 'luz') s.az = (s.az + 90) % 360;
    if (id === 'reset') this.depois(1500, () => { Object.assign(s, { mission: false, det: false, point: false, adcsDet: false, adcsBusca: false }); this.boot(); });
  }
}
