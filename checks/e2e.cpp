// Teste cruzado entre os quatro repositórios, com o código REAL de cada um:
//   PLD (Python, bytes gerados por gen_payload.py) -> OBC (payload_downlink.c) -> TT&C (obc_frames.h)
//   OBC (customTypes.h, quadro 'T')                -> TT&C (telemetry.h)
//   ADCS (obc_link.cpp, azimute e estado)          -> OBC (adcs_link.c)            -> TT&C (quadro 'Z')
//   TT&C (telecomando de 1 byte)                   -> OBC (customTypes.h, máscara 0x0F)
// Uso: e2e <bloco_payload.bin>     (saída: 0 se tudo compatível)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obc_frames.h"   // TT&C: Telemetry_t, Plane_t, TcsStatus_t, ObcFrameParser
#include "crc16.h"        // TT&C
#include "protocol.h"     // TT&C: CMD_MAX
#include "obc_link.h"     // ADCS
#include "config.h"       // ADCS

uint8_t g_adcs_tx[4096];
size_t g_adcs_tx_len = 0;

extern "C" {
size_t obc_frame_size_payload_rx(void);
size_t obc_sizeof_telemetry(void);
int obc_payload_to_frames(const uint8_t *, size_t, uint8_t *, size_t *, uint8_t *, size_t *,
                          unsigned *, unsigned *, unsigned *, int *, int16_t *);
size_t obc_build_T(uint8_t *out);
size_t obc_build_Z(const char az[6], uint8_t *out);
void obc_adcs_reset(void);
int obc_adcs_feed(uint8_t b, char az[6], uint8_t est[3]);
uint8_t obc_adcs_cmd(int i);
unsigned obc_adcs_baud(void);
}

static int falhas = 0, oks = 0;

// Grava o quadro em $FRAMES_DIR/<nome>.bin (usado pelo teste do ground_ui).
static void grava(const char *nome, const uint8_t *q, size_t n) {
  const char *dir = getenv("FRAMES_DIR");
  if (!dir) return;
  char path[512];
  snprintf(path, sizeof path, "%s/%s.bin", dir, nome);
  FILE *f = fopen(path, "wb");
  if (f) { fwrite(q, 1, n, f); fclose(f); }
}
// Par de subsistemas da verificação atual (vai para o results.json da página).
static const char *g_par = "";
#define CHECK(cond, ...) do { bool ok_ = (cond); if (ok_) oks++; else falhas++; \
  if (!ok_) { printf("  FALHA: " __VA_ARGS__); printf("\n"); } \
  printf("@@\t%s\t%d\t", g_par, ok_ ? 1 : 0); printf(__VA_ARGS__); printf("\n"); } while (0)
static bool perto(float a, float b) { return fabsf(a - b) < 1e-3f; }

// Passa um quadro do OBC pelo parser do TT&C, byte a byte, com lixo antes.
static bool ttcRecebe(ObcFrameParser &p, const uint8_t *q, size_t n, uint32_t &t) {
  bool ok = false;
  for (size_t i = 0; i < n; i++) ok = p.feed(q[i], t++);
  return ok && p.length() == n && memcmp(p.frame(), q, n) == 0;
}

static void testaPayload(const char *arq) {
  printf("[PLD -> OBC -> TT&C] bloco do Raspberry, quadros 'P' e 'H'\n");
  FILE *f = fopen(arq, "rb");
  static uint8_t bloco[8192];
  size_t n = f ? fread(bloco, 1, sizeof bloco, f) : 0;
  if (f) fclose(f);
  g_par = "PLD-OBC";
  CHECK(n == obc_frame_size_payload_rx(), "Pi manda %zu B, OBC espera %zu B por DMA", n, obc_frame_size_payload_rx());
  if (n != obc_frame_size_payload_rx()) return;

  static uint8_t qP[1024], qH[64];
  size_t lP = 0, lH = 0;
  unsigned val, vaz, desc;
  int tcsOk;
  int16_t tmin;
  obc_payload_to_frames(bloco, n, qP, &lP, qH, &lH, &val, &vaz, &desc, &tcsOk, &tmin);
  grava("P", qP, lP);
  grava("H", qH, lH);
  CHECK(val == 2 && vaz == 17 && desc == 1, "OBC: %u válidos, %u vazios, %u descartados (esperado 2/17/1)", val, vaz, desc);
  CHECK(tcsOk == 1, "OBC rejeitou o trailer TCS do Pi (magic/versão/CRC)");
  CHECK(tmin == -125, "OBC: menor sonda TCS = %d (esperado -125 = -1,25 °C)", tmin);

  g_par = "OBC-TTC";
  ObcFrameParser p;
  uint32_t t = 0;
  const uint8_t lixo[] = {0x00, 0xFF, 0x13};
  for (uint8_t b : lixo) p.feed(b, t++);
  CHECK(ttcRecebe(p, qP, lP, t), "TT&C não reconheceu o quadro 'P' do OBC (%zu B)", lP);
  CHECK(lP == PAYLOAD_HEADER_SIZE + 2 * sizeof(Plane_t), "tamanho do 'P' = %zu B", lP);
  g_par = "PLD-TTC";
  CHECK(qP[1] == 2, "contagem no 'P' = %u", qP[1]);
  Plane_t a, b;
  memcpy(&a, &qP[PAYLOAD_HEADER_SIZE], sizeof a);
  memcpy(&b, &qP[PAYLOAD_HEADER_SIZE + sizeof a], sizeof b);
  {   // cabeçalho do 'P' (missionTask do OBC): seq, tx_met_ms = maior met_s + tempo segurando, mensagens
    uint16_t seq; uint32_t tx, msgs;
    memcpy(&seq, &qP[2], 2); memcpy(&tx, &qP[4], 4); memcpy(&msgs, &qP[8], 4);
    CHECK(seq == 7 && tx == 20000 + 120, "cabeçalho do 'P': seq=%u tx_met_ms=%u (esperado 7 / 20120)", (unsigned)seq, (unsigned)tx);
    CHECK(tx >= a.last_pos_met_ms, "latência do avião 0 = %d ms (tx_met_ms - last_pos_met_ms)", (int)(tx - a.last_pos_met_ms));
  }
  CHECK(a.icao == 0xE48C01, "avião 0: icao 0x%06X", (unsigned)a.icao);
  CHECK(perto(a.latitude, -23.55f) && perto(a.longitude, -46.63f), "avião 0: posição %f/%f", a.latitude, a.longitude);
  CHECK(perto(a.altitude_ft, 35000) && perto(a.velocity_kt, 450.5f) && perto(a.track_deg, 90), "avião 0: alt/vel/rumo");
  CHECK(a.last_pos_met_ms == 11000, "avião 0: last_pos_met_ms=%u (esperado 11000)", (unsigned)a.last_pos_met_ms);
  CHECK(b.icao == 0x4B1817 && isnan(b.latitude) && isnan(b.longitude) && b.last_pos_met_ms == 0, "avião 1 (sem posição)");
  CHECK(perto(b.altitude_ft, 1000) && perto(b.velocity_kt, 120), "avião 1: alt/vel");

  g_par = "OBC-TTC";
  CHECK(ttcRecebe(p, qH, lH, t), "TT&C não reconheceu o quadro 'H' do OBC (%zu B)", lH);
  TcsStatus_t h;
  memcpy(&h, &qH[1], sizeof h);
  g_par = "PLD-TTC";
  CHECK(h.crc == crc16_ccitt_false(&qH[1], 30), "TT&C: CRC do TCS não confere");
  CHECK(h.temp_x100[0] == 2050 && h.temp_x100[1] == 2100 && h.temp_x100[2] == -125 && h.temp_x100[3] == 2200,
        "TT&C: sondas %d %d %d %d", h.temp_x100[0], h.temp_x100[1], h.temp_x100[2], h.temp_x100[3]);
  CHECK(h.duty[0] == 40 && h.duty[1] == 0 && h.missao == 1 && h.avioes == 2 && (h.flags & 1),
        "TT&C: duty %u/%u missão %u aviões %u flags %u", h.duty[0], h.duty[1], h.missao, h.avioes, h.flags);
}

static void testaTelemetria() {
  printf("[OBC -> TT&C] quadro 'T' (Telemetry_t)\n");
  g_par = "OBC-TTC";
  CHECK(obc_sizeof_telemetry() == sizeof(::Telemetry_t), "Telemetry_t: OBC %zu B, TT&C %zu B",
        obc_sizeof_telemetry(), sizeof(::Telemetry_t));
  uint8_t q[256];
  size_t n = obc_build_T(q);
  grava("T", q, n);
  uint8_t z[8];
  grava("Z", z, obc_build_Z("270.5", z));
  ObcFrameParser p;
  uint32_t t = 0;
  CHECK(ttcRecebe(p, q, n, t), "TT&C não reconheceu o 'T' (%zu B)", n);
  ::Telemetry_t m;
  memcpy(&m, &q[1], sizeof m);
  CHECK(m.hora == 1 && m.minuto == 2 && m.segundo == 3 && m.dia == 4 && m.mes == 5 && m.ano == 6, "RTC");
  CHECK(perto(m.temperatura_bateria, 7.5f) && perto(m.temperatura_estrutura, 8.5f) && perto(m.umidade, 9.5f)
        && perto(m.pressao, 10.5f) && m.deploy_antena == 1, "mecânica");
  CHECK(perto(m.tensao_13v8, 12.5f) && perto(m.tensao_5v, 13.5f) && perto(m.corrente_13v8, 14.5f)
        && perto(m.corrente_5v, 15.5f), "EPS barramentos");
  CHECK(perto(m.tensao_painel_solar_1, 16.5f) && perto(m.tensao_painel_solar_4, 19.5f), "painéis");
  CHECK(m.status_carregador_1 == 20 && m.falha_carregador_2 == 23 && m.adc_tensao_sistema_1 == 24
        && m.adc_corrente_sistema_2 == 31, "carregadores/ADC");
  CHECK(strcmp(m.angulo_apontamento, "270.5") == 0, "angulo_apontamento='%.6s'", m.angulo_apontamento);
  CHECK(m.tensao_bateria_1 == 3201 && m.carga_bateria_2 == 3304 && m.taxa_carga_descarga_bateria_1 == -35
        && m.taxa_carga_descarga_bateria_2 == 36, "baterias");
  CHECK(m.modo == 3 && m.estado == 5 && m.ultimo_tc == 0x09 && m.resultado_tc == 2 && m.seq_t == 201, "estado do OBC (modo, estado, último TC, resultado, seq)");
}

static void testaAdcs() {
  printf("[ADCS -> OBC -> TT&C] azimute \"ddd.d\"%s\n", ADCS_TEM_ESTADO ? " e estado \"SDBF!\"" : "");
  g_par = "ADCS-OBC";
  CHECK(UART_BAUD == obc_adcs_baud(), "baud ADCS %lu x OBC %u", (unsigned long)UART_BAUD, obc_adcs_baud());
  CHECK(CMD_DETUMBLING_INICIA == obc_adcs_cmd(0) && CMD_DETUMBLING_PARA == obc_adcs_cmd(1)
        && CMD_AZIMUTE_INICIA == obc_adcs_cmd(2) && CMD_AZIMUTE_PARA == obc_adcs_cmd(3), "códigos de comando 1-4");
#if ADCS_TEM_ESTADO
  CHECK(CMD_REINICIA == obc_adcs_cmd(4), "comando de reinício: ADCS %u x OBC %u", CMD_REINICIA, obc_adcs_cmd(4));
#else
  CHECK(false, "ADCS não implementa o comando 5 (reinício) que o OBC envia após 5 falhas");
  CHECK(false, "ADCS não envia o estado \"SDBF!\": o OBC conta falha a cada 5 s sem ele e reinicia o ADCS");
#endif

  ObcLink link;
  link.begin();
  obc_adcs_reset();
  int erros = 0, total = 0, errosZ = 0, estados = 0, errosEst = 0;
  // Todos os azimutes de 0.0 a 359.9 (e bordas), intercalados com estados, num fluxo contínuo.
  for (int d = -5; d <= 3605; d++) {
    float az = d / 10.0f;
    g_adcs_tx_len = 0;
    link.sendAzimuth(az);
#if ADCS_TEM_ESTADO
    if (d % 7 == 0) link.sendStatus(d & 1, (d >> 1) & 1, (uint8_t)((d / 7) % 5));
#endif
    char esperado[8];
    ObcLink::formatAzimuth(az, esperado);
    bool viuAz = false;
    for (size_t i = 0; i < g_adcs_tx_len; i++) {
      char rx[6];
      uint8_t est[3];
      int tipo = obc_adcs_feed(g_adcs_tx[i], rx, est);
      if (tipo == 1) {
        viuAz = true;
        if (strcmp(rx, esperado) != 0) erros++;
        // e o OBC repassa ao TT&C num 'Z'
        uint8_t q[8];
        size_t n = obc_build_Z(rx, q);
        ObcFrameParser p;
        uint32_t t = 0;
        if (!ttcRecebe(p, q, n, t)) errosZ++;
      } else if (tipo == 2) {
#if ADCS_TEM_ESTADO
        int k = d;
        estados++;
        if (est[0] != (k & 1) || est[1] != ((k >> 1) & 1) || est[2] != (k / 7) % 5) errosEst++;
#endif
      }
    }
    if (!viuAz) erros++;
    total++;
  }
  CHECK(erros == 0, "varredura 000.0-359.9: %d de %d azimutes do ADCS lidos certos pelo OBC", total - erros, total);
#if ADCS_TEM_ESTADO
  CHECK(errosEst == 0 && estados > 0, "estado SDBF!: %d de %d mensagens decodificadas certas pelo OBC", estados - errosEst, estados);
#endif
  printf("@@M\tazimutes\t%d\t%d\n", total, erros);
  g_par = "ADCS-TTC";
  CHECK(errosZ == 0, "azimutes repassados no quadro 'Z': %d de %d aceitos pelo TT&C", total - errosZ, total);
}

static void testaTelecomandos() {
  printf("[TT&C -> OBC] telecomandos de 1 byte (bits Mission/Deploy/Detumbling/Pointing)\n");
  // O TT&C repassa ao OBC qualquer byte <= CMD_MAX; o OBC aceita só bits em 0x0F.
  g_par = "TTC-OBC";
  CHECK(CMD_MAX == 0x0F, "CMD_MAX do TT&C = 0x%02X, máscara do OBC = 0x0F", CMD_MAX);
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "uso: e2e bloco.bin [payload,telemetria,adcs,telecomandos]\n"); return 2; }
  const char *so = argc > 2 ? argv[2] : "payload,telemetria,adcs,telecomandos";
  if (strstr(so, "payload")) testaPayload(argv[1]);
  if (strstr(so, "telemetria")) testaTelemetria();
  if (strstr(so, "adcs")) testaAdcs();
  if (strstr(so, "telecomandos")) testaTelecomandos();
  printf("\n%d verificações OK, %d falhas\n", oks, falhas);
  return falhas ? 1 : 0;
}
