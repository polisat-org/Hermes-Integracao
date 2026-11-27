// Enlace rádio TT&C do satélite <-> antena de solo, com os sketches REAIS rodando lado a lado:
//   OBC (quadros reais T/P/H/Z) -> cubesat_ttc.ino -> E32 -> ar -> E32 -> ground_ttc.ino -> USB do PC
//   PC (telecomando de 1 byte) -> ground_ttc.ino -> ar -> cubesat_ttc.ino -> UART do OBC
// O E32-433T20D é simulado: modo de configuração (C1 C1 C1 / C2 ...), modo transparente, AUX baixo
// enquanto transmite, half-duplex (quem está transmitindo não recebe) e entrega só se endereço, canal
// e taxa de ar forem iguais nos dois módulos. O tempo de ar é uma ESTIMATIVA (bytes*8/taxa + preâmbulo
// por subpacote de 58 B); serve para comparar cenários, não para substituir o teste em campo.
// Uso: radio_link <pasta com T.bin P.bin H.bin Z.bin> [completo|ciclo]   (AIR_SPED=0x1A..0x1C)
#include <Arduino.h>
#include <chrono>
#include <thread>
#include <vector>
#include <string>
#include <stdlib.h>
#include <stdarg.h>
#include <map>

#include "obc_frames.h"   // TT&C: obcFrameSize, tamanhos dos quadros

// ------------------------------------------------------------------ tempo e pinos (stub do Arduino)
static const double ESCALA = getenv("SIM_ESCALA") ? atof(getenv("SIM_ESCALA")) : 4.0;
static const auto T0 = std::chrono::steady_clock::now();
thread_local Board *g_board = nullptr;
uint32_t millis() {
  return (uint32_t)(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - T0).count() * ESCALA);
}
void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::microseconds((long)(ms * 1000.0 / ESCALA))); }
void pinMode(uint8_t, uint8_t) {}
void digitalWrite(uint8_t p, uint8_t v) { if (g_board && p < 64) g_board->pinos[p] = v; }
int digitalRead(uint8_t p) {
  if (g_board && p == g_board->auxPin) return (int32_t)(g_board->auxOcupadoAte.load() - millis()) > 0 ? LOW : HIGH;
  return g_board && p < 64 ? g_board->pinos[p] : LOW;
}

namespace sat { HardwareSerial &usb(); HardwareSerial &radio(); HardwareSerial &obc(); void roda(Board *, std::atomic<bool> &); }
namespace gnd { HardwareSerial &usb(); HardwareSerial &radio(); void roda(Board *, std::atomic<bool> &); }

// ------------------------------------------------------------------ E32 e o "ar"
static const uint8_t M0 = 18, M1 = 5, AUX = 15;    // iguais nos dois sketches
struct Pacote { int de; uint32_t t0, t1; std::vector<uint8_t> b; };
struct Radio {
  Board *placa; HardwareSerial *ser;
  uint8_t cfg[5] = {0x00, 0x00, 0x1A, 0x17, 0x47};   // ADDH ADDL SPED(9600, 2,4k) CHAN(433 MHz) OPTION em 10 dBm: o configure() precisa subir para 20 dBm
  std::vector<uint8_t> cmd;
  uint32_t livreEm = 0;
  std::vector<std::pair<uint32_t, uint32_t>> tx;      // intervalos em que transmitiu
};
static Radio R[2];               // 0 = satélite, 1 = solo
static std::mutex arM;
static std::vector<Pacote> noAr;
static int perdidosColisao = 0, perdidosConfig = 0, perdidosRegra = 0, pacotesAr = 0;
static uint32_t tempoArTotal[2] = {0, 0};
// regra de perda do cenário: devolve true para derrubar o pacote
static std::function<bool(const Pacote &)> regraPerda;

static double taxaAr(uint8_t sped) {
  static const double t[8] = {300, 1200, 2400, 4800, 9600, 19200, 19200, 19200};
  return t[sped & 7];
}
static uint32_t tempoAr(size_t n, uint8_t sped) {
  double r = taxaAr(sped);
  size_t sub = (n + 57) / 58;
  return (uint32_t)(n * 8 * 1000.0 / r + sub * 25.0 * 2400.0 / r + 0.5);
}

static void e32Escreve(int i, const uint8_t *d, size_t n) {
  Radio &r = R[i];
  if (r.placa->pinos[M0] && r.placa->pinos[M1]) {        // modo de configuração
    r.cmd.insert(r.cmd.end(), d, d + n);
    if (r.cmd.size() >= 3 && r.cmd[0] == 0xC1 && r.cmd[1] == 0xC1 && r.cmd[2] == 0xC1) {
      // O E32 real responde ao C1 C1 C1 com cabeçalho C0 (medido: C0 00 00 1A 17 44)
      uint8_t resp[6] = {0xC0}; memcpy(resp + 1, r.cfg, 5); r.cmd.clear(); r.ser->injeta(resp, 6);
    } else if (r.cmd.size() >= 6 && (r.cmd[0] == 0xC0 || r.cmd[0] == 0xC2)) {
      memcpy(r.cfg, &r.cmd[1], 5);
      uint8_t resp[6]; resp[0] = r.cmd[0]; memcpy(resp + 1, r.cfg, 5); r.cmd.clear(); r.ser->injeta(resp, 6);
    } else if (!r.cmd.empty() && r.cmd[0] != 0xC0 && r.cmd[0] != 0xC1 && r.cmd[0] != 0xC2) {
      r.cmd.clear();
    }
    return;
  }
  std::lock_guard<std::mutex> l(arM);
  uint32_t agora = millis();
  uint32_t t0 = std::max(agora, r.livreEm) + (uint32_t)(n * 10 * 1000 / 9600);   // UART 9600 até o módulo
  uint32_t t1 = t0 + tempoAr(n, r.cfg[2]);
  r.livreEm = t1;
  r.placa->auxOcupadoAte = t1;
  r.tx.push_back({t0, t1});
  tempoArTotal[i] += t1 - t0;
  noAr.push_back({i, t0, t1, std::vector<uint8_t>(d, d + n)});
}

static void arLoop(std::atomic<bool> &parar) {
  while (!parar) {
    std::vector<Pacote> entregar;
    {
      std::lock_guard<std::mutex> l(arM);
      uint32_t agora = millis();
      for (size_t k = 0; k < noAr.size();) {
        if ((int32_t)(agora - noAr[k].t1) >= 0) { entregar.push_back(noAr[k]); noAr.erase(noAr.begin() + k); }
        else k++;
      }
    }
    for (auto &p : entregar) {
      Radio &de = R[p.de], &para = R[1 - p.de];
      pacotesAr++;
      if (memcmp(de.cfg, para.cfg, 4) != 0) { perdidosConfig++; continue; }   // ADDH ADDL SPED CHAN
      bool colide = false;
      { std::lock_guard<std::mutex> l(arM);
        for (auto &iv : para.tx) if (iv.first < p.t1 && iv.second > p.t0) { colide = true; break; } }
      if (colide) { perdidosColisao++; continue; }
      if (regraPerda && regraPerda(p)) { perdidosRegra++; continue; }
      para.ser->injeta(p.b.data(), p.b.size());
    }
    delay(1);
  }
}

// ------------------------------------------------------------------ OBC e PC simulados
static std::mutex ioM;
static std::vector<uint8_t> naUartDoObc, naUsbDoPc;
static int falhas = 0, oks = 0;
static void check(const char *par, bool ok, const std::string &msg) {
  (ok ? oks : falhas)++;
  printf("  %s %s\n@@\t%s\t%d\t%s\n", ok ? "ok   " : "FALHA", msg.c_str(), par, ok ? 1 : 0, msg.c_str());
  fflush(stdout);
}
static std::string fmt(const char *f, ...) {
  char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}
static bool espera(std::function<bool()> cond, uint32_t msVirt) {
  uint32_t ini = millis();
  while ((uint32_t)(millis() - ini) < msVirt) { if (cond()) return true; delay(5); }
  return cond();
}
// OBC manda um quadro pela USART1 a 9600 (≈1,04 ms por byte).
static void obcEnvia(const std::vector<uint8_t> &q) {
  for (size_t i = 0; i < q.size(); i += 8) {
    size_t n = std::min<size_t>(8, q.size() - i);
    sat::obc().injeta(q.data() + i, n);
    delay((uint32_t)(n * 10 * 1000 / 9600));
  }
}
static void pcEnvia(uint8_t tc) { gnd::usb().injeta(&tc, 1); }

// Separa a saída USB do solo em quadros do OBC e respostas 'A' cmd status.
struct SaidaUsb { std::vector<std::vector<uint8_t>> quadros; std::vector<std::pair<uint8_t, uint8_t>> resp; size_t lixo = 0; };
static SaidaUsb parseUsb() {
  std::lock_guard<std::mutex> l(ioM);
  SaidaUsb s; const auto &u = naUsbDoPc; size_t i = 0;
  while (i < u.size()) {
    if (u[i] == CMD_RESPONSE_ID) { if (i + 3 > u.size()) break; s.resp.push_back({u[i + 1], u[i + 2]}); i += 3; continue; }
    size_t n = obcFrameSize(u[i], i + 1 < u.size() ? u[i + 1] : 0);
    if (n == 0) { s.lixo++; i++; continue; }
    if (i + n > u.size()) break;
    s.quadros.emplace_back(u.begin() + i, u.begin() + i + n); i += n;
  }
  return s;
}
static size_t nUsb() { std::lock_guard<std::mutex> l(ioM); return naUsbDoPc.size(); }
static size_t nObc() { std::lock_guard<std::mutex> l(ioM); return naUartDoObc.size(); }
static std::vector<uint8_t> le(const std::string &p) {
  std::vector<uint8_t> v; FILE *f = fopen(p.c_str(), "rb"); if (!f) return v;
  uint8_t b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n); fclose(f); return v;
}
static int tipo(const Pacote &p) { return p.b.size() >= 3 && p.b[0] == RDT_MAGIC0 && p.b[1] == RDT_MAGIC1 ? p.b[2] : 0; }

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "uso: radio_link <pasta dos quadros> [completo|ciclo]\n"); return 2; }
  std::string dir = argv[1], modo = argc > 2 ? argv[2] : "completo";
  uint8_t sped = getenv("AIR_SPED") ? (uint8_t)strtol(getenv("AIR_SPED"), nullptr, 0) : 0x1A;
  srand(1234);
  std::map<char, std::vector<uint8_t>> Q;
  for (char k : std::string("TPHZ")) {
    Q[k] = le(dir + "/" + k + ".bin");
    if (Q[k].size() < (k == 'P' ? PAYLOAD_HEADER_SIZE + sizeof(Plane_t) : 2)) {
      fprintf(stderr, "faltam os quadros do OBC em %s (%c.bin): gere com o e2e (FRAMES_DIR)\n", dir.c_str(), k);
      return 2;
    }
  }
  // 'P' cheio: 20 aviões (o maior quadro do OBC, 732 B), repetindo o 1º avião real
  std::vector<uint8_t> P20(Q['P'].begin(), Q['P'].begin() + PAYLOAD_HEADER_SIZE);   // cabeçalho real (seq, tx_met_ms, mensagens)
  P20[1] = 20;
  for (int i = 0; i < 20; i++) P20.insert(P20.end(), Q['P'].begin() + PAYLOAD_HEADER_SIZE, Q['P'].begin() + PAYLOAD_HEADER_SIZE + sizeof(Plane_t));

  Board bs, bg; bs.nome = "sat"; bg.nome = "solo"; bs.auxPin = bg.auxPin = AUX;
  R[0].placa = &bs; R[0].ser = &sat::radio(); R[1].placa = &bg; R[1].ser = &gnd::radio();
  R[0].cfg[2] = R[1].cfg[2] = sped;
  sat::radio().aoEscrever = [](const uint8_t *d, size_t n) { e32Escreve(0, d, n); };
  gnd::radio().aoEscrever = [](const uint8_t *d, size_t n) { e32Escreve(1, d, n); };
  sat::obc().aoEscrever = [](const uint8_t *d, size_t n) { std::lock_guard<std::mutex> l(ioM); naUartDoObc.insert(naUartDoObc.end(), d, d + n); };
  gnd::usb().aoEscrever = [](const uint8_t *d, size_t n) { std::lock_guard<std::mutex> l(ioM); naUsbDoPc.insert(naUsbDoPc.end(), d, d + n); };

  std::atomic<bool> parar{false};
  std::thread ta(arLoop, std::ref(parar));
  std::thread ts(sat::roda, &bs, std::ref(parar));
  std::thread tg(gnd::roda, &bg, std::ref(parar));
  delay(1500);   // setup(): begin + configure do E32 nos dois lados

  const char *PAR = "TTC-ANTENA";
  if (modo == "completo") {
    printf("[E32] configuração dos dois módulos depois do setup()\n");
    check(PAR, R[0].cfg[4] == R[1].cfg[4] && (R[0].cfg[4] & 3) == 0,
          fmt("potência: satélite OPTION 0x%02X, solo 0x%02X (20 dBm = bits 1-0 em 00)", R[0].cfg[4], R[1].cfg[4]));
    check(PAR, (R[0].cfg[2] & 7) == 3 && (R[1].cfg[2] & 7) == 3 && (R[0].cfg[2] & 0xF8) == (sped & 0xF8),
          fmt("taxa no ar: satélite SPED 0x%02X, solo 0x%02X (4,8 kbps = bits 2-0 em 011; módulo começou em 0x%02X; UART mantida)",
              R[0].cfg[2], R[1].cfg[2], sped));
    check(PAR, memcmp(R[0].cfg, R[1].cfg, 4) == 0,
          fmt("endereço/taxa/canal iguais: sat %02X%02X SPED %02X CHAN %02X × solo %02X%02X SPED %02X CHAN %02X",
              R[0].cfg[0], R[0].cfg[1], R[0].cfg[2], R[0].cfg[3], R[1].cfg[0], R[1].cfg[1], R[1].cfg[2], R[1].cfg[3]));
    check("TTC-OBC", sat::obc().baud() == 9600, fmt("cubesat_ttc: UART do OBC a %u (OBC USART1 9600)", sat::obc().baud()));

    printf("[OBC -> satélite -> ar -> antena de solo -> USB] quadros reais do OBC\n");
    std::vector<std::pair<std::string, std::vector<uint8_t>>> seq = {
        {"T telemetria", Q['T']}, {"P aviões (2)", Q['P']}, {"H térmico", Q['H']}, {"Z azimute", Q['Z']}, {"P aviões (20, 732 B)", P20}};
    size_t antes = 0;
    for (auto &[nome, q] : seq) {
      uint32_t t = millis();
      obcEnvia(q);
      bool ok = espera([&] { return nUsb() >= antes + q.size(); }, 15000);
      uint32_t lat = millis() - t;
      std::vector<uint8_t> chegou;
      { std::lock_guard<std::mutex> l(ioM); if (naUsbDoPc.size() >= antes + q.size()) chegou.assign(naUsbDoPc.begin() + antes, naUsbDoPc.begin() + antes + q.size()); }
      ok = ok && chegou == q;
      check(PAR, ok, fmt("quadro %s (%zu B) chegou idêntico na USB do solo em %.1f s", nome.c_str(), q.size(), lat / 1000.0));
      antes = nUsb();
    }

    printf("[PC -> antena de solo -> ar -> satélite -> OBC] 16 telecomandos\n");
    bool tcOk = true; int respOk = 0; size_t base = nObc();
    for (int m = 0; m <= 0x0F; m++) {
      size_t nr = parseUsb().resp.size();
      pcEnvia((uint8_t)m);
      bool r = espera([&] { return parseUsb().resp.size() > nr; }, 20000);
      auto s = parseUsb();
      if (r && s.resp.back().first == m && s.resp.back().second == CMD_STATUS_OK) respOk++;
      espera([&] { return nObc() >= base + m + 1; }, 2000);
    }
    { std::lock_guard<std::mutex> l(ioM);
      tcOk = naUartDoObc.size() == base + 16;
      for (int m = 0; tcOk && m <= 0x0F; m++) tcOk = naUartDoObc[base + m] == m; }
    check(PAR, tcOk, fmt("OBC recebeu os 16 telecomandos 0x00-0x0F, uma vez cada e em ordem (%zu bytes)", nObc() - base));
    check(PAR, respOk == 16, fmt("solo devolveu 'A' cmd OK (0x00) ao PC para %d de 16 telecomandos", respOk));

    printf("[simultâneo] telecomando enquanto o satélite manda o 'P' de 732 B\n");
    { size_t u0 = nUsb(), o0 = nObc();
      std::thread t([&] { obcEnvia(P20); });
      delay(800); pcEnvia(0x05); t.join();
      bool d = espera([&] { return nUsb() >= u0 + P20.size() + 3; }, 30000);
      bool c = espera([&] { return nObc() == o0 + 1; }, 5000);
      auto s = parseUsb();
      check(PAR, d && !s.quadros.empty() && s.quadros.back() == P20, "downlink do 'P' de 732 B completo apesar do telecomando no meio");
      check(PAR, c && naUartDoObc.back() == 0x05, fmt("telecomando 0x05 entregue ao OBC durante o downlink (%zu byte(s))", nObc() - o0)); }

    printf("[perdas] fragmento de dados e ACKs perdidos no ar\n");
    { int dadoSat = 0, ackSolo = 0, ackSat = 0;
      regraPerda = [&](const Pacote &p) {
        if (p.de == 0 && tipo(p) == RDT_TYPE_DATA && p.b[6] == 2 && dadoSat++ == 0) return true;   // 3º fragmento, 1ª vez
        if (p.de == 1 && tipo(p) == RDT_TYPE_ACK && ackSolo++ == 1) return true;                    // 2º ACK do solo
        if (p.de == 0 && tipo(p) == RDT_TYPE_ACK && ackSat++ == 0) return true;                     // 1º ACK do satélite
        return false;
      };
      size_t q0 = parseUsb().quadros.size(), o0 = nObc();
      obcEnvia(P20);
      bool d = espera([&] { return parseUsb().quadros.size() > q0; }, 30000);
      delay(3000);
      auto s = parseUsb();
      check(PAR, d && s.quadros.size() == q0 + 1 && s.quadros.back() == P20,
            fmt("'P' de 732 B entregue uma vez só (fragmento e ACK retransmitidos; %zu quadro(s) novo(s))", s.quadros.size() - q0));
      pcEnvia(0x09);
      espera([&] { return nObc() > o0; }, 20000);
      delay(6000);
      check(PAR, nObc() == o0 + 1 && naUartDoObc.back() == 0x09,
            fmt("telecomando 0x09 com o ACK do satélite perdido: OBC recebeu %zu vez(es) (esperado 1, sem duplicata)", nObc() - o0));
      regraPerda = nullptr; }
  }

  // Um ciclo de missão: a cada 5 s o OBC manda 'P' (20 aviões) + 'H', 'Z' a cada 1 s; 'T' uma vez.
  printf("[ciclo de missão] 3 ciclos de 5 s (P de 732 B + H + 5 Z), air rate %.1f kbps (estimativa)\n", taxaAr(R[0].cfg[2]) / 1000);
  { size_t q0 = parseUsb().quadros.size(); int enviados = 0;
    uint32_t ar0 = tempoArTotal[0] + tempoArTotal[1];
    std::atomic<bool> fim{false};
    uint32_t ini = millis();
    std::thread obc([&] {
      for (int c = 0; c < 3; c++) {
        uint32_t tc = ini + c * 5000;
        while ((int32_t)(millis() - tc) < 0) delay(5);
        obcEnvia(P20); obcEnvia(Q['H']); enviados += 2;
        if (c == 0) { obcEnvia(Q['T']); enviados++; }
        for (int z = 0; z < 5; z++) {
          uint32_t tz = tc + 1000 * z + 900;
          while ((int32_t)(millis() - tz) < 0) delay(5);
          obcEnvia(Q['Z']); enviados++;
        }
      }
      fim = true;
    });
    obc.join();
    uint32_t fimObc = millis();
    espera([&] { return (int)(parseUsb().quadros.size() - q0) >= enviados; }, 60000);
    uint32_t atraso = millis() - fimObc;
    int chegaram = (int)(parseUsb().quadros.size() - q0);
    double ocup = (tempoArTotal[0] + tempoArTotal[1] - ar0) / (double)(millis() - ini);
    check("TTC-ANTENA", chegaram == enviados, fmt("ciclo a %.1f kbps: %d de %d quadros chegaram ao solo", taxaAr(R[0].cfg[2]) / 1000, chegaram, enviados));
    check("TTC-ANTENA", atraso < 5000,
          fmt("ciclo a %.1f kbps: o solo terminou de receber %.1f s depois do último quadro do OBC; canal ocupado %.0f%% do tempo (estimativa)",
              taxaAr(R[0].cfg[2]) / 1000, atraso / 1000.0, ocup * 100));
    printf("@@M\tciclo_%02X\t%.1f\t%.0f\n", sped, atraso / 1000.0, ocup * 100);
  }

  parar = true; ta.join(); ts.join(); tg.join();
  printf("\nenlace: %d pacotes no ar, %d perdidos por colisão/half-duplex, %d por regra do teste, %d por configuração diferente\n",
         pacotesAr, perdidosColisao, perdidosRegra, perdidosConfig);
  printf("%d verificações OK, %d falhas\n", oks, falhas);
  return falhas ? 1 : 0;
}
