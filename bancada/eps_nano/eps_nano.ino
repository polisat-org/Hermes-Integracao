// Firmware da placa da EPS rodando num Arduino Nano (ATmega328P, 5 V) no lugar do STM32 do OBC.
// Mesma lógica do ../eps_mp2733_esp32 (porte do OBC/.../Core/Src/eps.c), adaptada ao AVR: textos em flash (F()),
// sem printf de float, Wire do AVR. O Nano é 5 V, como os pull-ups do barramento da EPS: liga direto, sem conversor.
//
//   MUX PCA9548A 0x70, no J1 (pino 18 = SCL, pino 22 = SDA)
//     canal 0: MP2733 0x4B + MAX17048 0x36 (bateria 1)     canal 2: INA3221 0x40 (paineis SP1..SP3)
//     canal 1: MP2733 0x4B + MAX17048 0x36 (bateria 2)     canal 3: INA3221 0x41 (13V8, 5V com shunt de 4 mOhm; SP3)
//
// MP2733: tabela do MP2733_Init() do OBC, com IIN_LIM = 1000 mA, VIN_MIN = 3,7 V, ICC = 1000 mA (0x11) e
// BAT_LOADEN = 0 e EN_CHG_NTC = 0 (REG02 0xC9: no esquematico o NTC nao tem termistor; com o negativo da bateria
// no GND, R5/R6 dao 29% = 'NTC hot' e a carga ficaria suspensa). Keepalive a cada 5 s reaplica IIN_LIM, ICC e VIN_MIN (um POR do MP2733 volta VIN_MIN a 4,3 V)
// e reinicia o watchdog do MP2733 (o OBC nao reinicia; sem isso ele expira em 40 s e desfaz a configuracao).
//
// Ligação: Nano A4 = SDA, A5 = SCL, GND = GND. Não ligue o 5V do Nano na EPS.
// Com VIN = 0 V e o BATTFET desligado, o SYS fica sem tensão, o boost de 5 V não liga e o MUX/pull-ups ficam sem
// alimentação: não há I2C. Nesse caso, ligue o 5V do Nano no J2 pino 21 (5VN) só enquanto o 5 V da EPS estiver ausente.
// No boot, ANTES de configurar, lê Fault/Status do IC1 de cada Battery Controller (comando v repete).
// Monitor serial 115200. Comandos: v (falhas) l (decodifica MP2733) s (varre I2C) t (telemetria agora) a (ADC do MP2733)
//                                  f (BATTFET_DIS=0) w (watchdog do MP2733) c (liga/desliga telemetria periódica)
#include <Wire.h>
#include <stdarg.h>

static const uint8_t MUX_ADDR = 0x70, MP_ADDR = 0x4B, MAX_ADDR = 0x36, INA1_ADDR = 0x40, INA2_ADDR = 0x41;
static const uint8_t CH_BAT1 = 0, CH_BAT2 = 1, CH_INA1 = 2, CH_INA2 = 3;
static const float SHUNT_OHM = 0.004f;
static const uint32_t KEEPALIVE_MS = 5000, LEITURA_MS = 10000;

enum { TEM_MUX = 1, TEM_MP1 = 2, TEM_MP2 = 4, TEM_MAX1 = 8, TEM_MAX2 = 16, TEM_INA1 = 32, TEM_INA2 = 64 };
static uint8_t tem = 0;
static bool periodico = true;

// {registrador, valor}: MP2733_Init() do OBC com as mudanças do cabeçalho
static const uint8_t MP_CFG[][2] PROGMEM = {
  { 0x00, 0x52 }, { 0x01, 0x00 }, { 0x02, 0xC9 }, { 0x03, 0x10 }, { 0x04, 0x5D }, { 0x05, 0x91 }, { 0x06, 0x22 },
  { 0x07, 0xA0 }, { 0x08, 0x95 }, { 0x0A, 0x58 }, { 0x0B, 0xC0 }, { 0x15, 0xE0 }, { 0x16, 0xEE } };
static const uint8_t N_CFG = sizeof(MP_CFG) / 2;
// {registrador, máscara, valor} reaplicados no keepalive
// REG04h bits 3-1 = VSYS_MIN: 110 = 3,675 V -> sistema regulado em 3,675 + VTRACK 0,15 = ~3,82 V (volta a 3,6 V num POR)
static const uint8_t MP_LIM[][3] = { { 0x00, 0x7F, 0x52 }, { 0x05, 0x7F, 0x11 }, { 0x01, 0x7F, 0x00 }, { 0x04, 0x0E, 0x0C } };

// ---------------- saída ----------------
static char linha[200];
static void pf(const __FlashStringHelper *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  vsnprintf_P(linha, sizeof linha, (const char *)fmt, ap);
  va_end(ap);
  Serial.print(linha);
}
static void pfl(float v, uint8_t casas) { Serial.print(v, casas); }

// ---------------- I2C ----------------
static bool existe(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
static bool mux(uint8_t v) { Wire.beginTransmission(MUX_ADDR); Wire.write(v); return Wire.endTransmission() == 0; }
static bool muxCanal(uint8_t ch) { return mux((uint8_t)(1u << ch)); }
static void muxDesliga() { mux(0); }

static bool le8(uint8_t a, uint8_t reg, uint8_t &v) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(a, (uint8_t)1) != 1) return false;
  v = Wire.read(); return true;
}
static bool escreve8(uint8_t a, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(v); return Wire.endTransmission() == 0;
}
static bool le16(uint8_t a, uint8_t reg, uint16_t &v) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(a, (uint8_t)2) != 2) return false;
  v = (uint16_t)Wire.read() << 8; v |= Wire.read(); return true;
}
static bool escreve16(uint8_t a, uint8_t reg, uint16_t v) {
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(v >> 8); Wire.write(v & 0xFF); return Wire.endTransmission() == 0;
}
static bool le(uint8_t reg, uint8_t &v) { return le8(MP_ADDR, reg, v); }
static bool escreve(uint8_t reg, uint8_t v) { return escreve8(MP_ADDR, reg, v); }

static void iniciaI2C() {
  Wire.begin();
  Wire.setClock(100000);
  Wire.setWireTimeout(25000, true);
  // Wire.begin() liga os pull-ups internos (5 V); a EPS já tem 10k para 5 V, não precisa somar.
  digitalWrite(SDA, LOW); digitalWrite(SCL, LOW);
}

// ---------------- MP2733 ----------------
static void mpLimites(bool avisa) {
  for (uint8_t i = 0; i < sizeof(MP_LIM) / sizeof(MP_LIM[0]); i++) {
    uint8_t v;
    if (!le(MP_LIM[i][0], v)) continue;
    uint8_t novo = (v & ~MP_LIM[i][1]) | (MP_LIM[i][2] & MP_LIM[i][1]);
    if (novo == v) continue;
    escreve(MP_LIM[i][0], novo);
    if (avisa) pf(F("[%7lus] keepalive REG%02Xh 0x%02X -> 0x%02X%S\n"), millis() / 1000, MP_LIM[i][0], v, novo,
                  MP_LIM[i][0] == 1 ? PSTR(" (VIN_MIN voltou ao padrao: MP2733 reiniciou?)") : PSTR(""));
  }
  // Reinicia o watchdog do MP2733 (WATCHDOG_TIMER_RESET, REG08h bit 3; volta a 0 sozinho). Sem isso ele expira a
  // cada 40 s e devolve os registradores "reset by WTD" (REG02..REG08, REG0A, REG16...) ao padrao de fabrica.
  // O OBC nao faz isso; aqui roda junto com o keepalive de 5 s.
  uint8_t r8;
  if (le(0x08, r8)) escreve(0x08, r8 | 0x08);
}

static bool mpSetup(uint8_t b) {
  uint8_t st;
  if (!existe(MP_ADDR) || !le(0x0C, st)) return false;
  bool ok = true;
  for (uint8_t i = 0; i < N_CFG; i++) ok &= escreve(pgm_read_byte(&MP_CFG[i][0]), pgm_read_byte(&MP_CFG[i][1]));
  mpLimites(false);
  uint8_t erros = 0;
  for (uint8_t i = 0; i < N_CFG; i++) {
    uint8_t r = pgm_read_byte(&MP_CFG[i][0]), c = pgm_read_byte(&MP_CFG[i][1]), v = 0;
    if (r == 0x15) continue;  // bit 7 só leitura
    if (!le(r, v) || v != c) { erros++; pf(F("  bat%d: REG%02Xh gravei 0x%02X, li 0x%02X\n"), b + 1, r, c, v); }
  }
  pf(F("  MP2733 bat%d configurado%S: IIN_LIM 1 A, VIN_MIN 3,7 V, ICC 1 A, VBATT_REG 4,2 V, VSYS_MIN 3,675 V\n"), b + 1,
     erros ? PSTR(" COM DIFERENCAS") : PSTR(""));
  return ok;
}

// ---------------- MAX17048 / INA3221 ----------------
// HIBRT (0x0A) = 0: hibernação desligada. Em hibernação o MAX17048 só mede a cada ~45 s (com corrente baixa
// ele entra sozinho); ativo, mede VCELL a cada 250 ms e atualiza SOC/CRATE a cada ~1 s. Gasta alguns uA a mais.
static bool maxSetup() { uint16_t v; if (!existe(MAX_ADDR)) return false; delay(10); escreve16(MAX_ADDR, 0x0A, 0x0000); return le16(MAX_ADDR, 0x08, v); }

static bool inaSetup(uint8_t a) {
  if (!existe(a)) return false;
  escreve16(a, 0x00, 0x8000); delay(10);
  return escreve16(a, 0x00, 0x7000 | (4 << 6) | (4 << 3) | 7);  // = INA3221_default_config() do OBC
}
static bool inaBus(uint8_t a, uint8_t ch, float &v) { uint16_t r; if (!le16(a, 2 * ch, r)) return false; v = (r >> 3) * 0.008f; return true; }
static bool inaShunt(uint8_t a, uint8_t ch, float &mv) { uint16_t r; if (!le16(a, 2 * ch - 1, r)) return false; mv = ((int16_t)r >> 3) * 0.04f; return true; }

// ---------------- eps_init / eps_keepalive / eps_ler ----------------
static void epsInit(bool avisa) {
  if (!(tem & TEM_MUX)) {
    if (!existe(MUX_ADDR)) { if (avisa) pf(F("  MUX 0x70 nao responde\n")); return; }
    tem |= TEM_MUX;
  }
  for (uint8_t b = 0; b < 2; b++) {
    uint8_t bitMp = b ? TEM_MP2 : TEM_MP1, bitMax = b ? TEM_MAX2 : TEM_MAX1;
    if ((tem & bitMp) && (tem & bitMax)) continue;
    if (!muxCanal(b)) continue;
    if (!(tem & bitMp) && mpSetup(b)) tem |= bitMp;
    if (!(tem & bitMax) && maxSetup()) tem |= bitMax;
  }
  if (!(tem & TEM_INA1) && muxCanal(CH_INA1) && inaSetup(INA1_ADDR)) tem |= TEM_INA1;
  if (!(tem & TEM_INA2) && muxCanal(CH_INA2) && inaSetup(INA2_ADDR)) tem |= TEM_INA2;
  muxDesliga();
  if (avisa) pf(F("eps presentes=0x%02X mux=%d mp1=%d mp2=%d max1=%d max2=%d ina1=%d ina2=%d\n"), tem, !!(tem & TEM_MUX),
                !!(tem & TEM_MP1), !!(tem & TEM_MP2), !!(tem & TEM_MAX1), !!(tem & TEM_MAX2), !!(tem & TEM_INA1), !!(tem & TEM_INA2));
}

static void epsKeepalive() {
  if (!(tem & TEM_MUX)) return;
  if ((tem & TEM_MP1) && muxCanal(CH_BAT1)) mpLimites(true);
  if ((tem & TEM_MP2) && muxCanal(CH_BAT2)) mpLimites(true);
  muxDesliga();
}

static const char *chgTxt(uint8_t st) {
  switch ((st >> 3) & 3) { case 0: return PSTR("nao carregando"); case 1: return PSTR("trickle"); case 2: return PSTR("corrente constante"); }
  return PSTR("completa");
}

static void epsLer() {
  if (!(tem & TEM_MUX)) { epsInit(false); if (!(tem & TEM_MUX)) { pf(F("tm: EPS nao responde (MUX 0x70)\n")); return; } }
  pf(F("\n[%7lus] tm\n"), millis() / 1000);
  for (uint8_t b = 0; b < 2; b++) {
    if (!muxCanal(b)) continue;
    pf(F("  bat%d:"), b + 1);
    if (tem & (b ? TEM_MP2 : TEM_MP1)) {
      mpLimites(true);
      uint8_t st = 0, fl = 0, r0a = 0;
      if (le(0x0C, st) & le(0x0D, fl) & le(0x0A, r0a))
        pf(F(" chg=%02X/%02X (%S, %S%S%S%S) BATTFET_DIS=%d"), st, fl, chgTxt(st), (st >> 5) ? PSTR("com entrada") : PSTR("sem entrada"),
           fl & 0x20 ? PSTR(", INPUT_FAULT") : PSTR(""), fl & 0x07 ? PSTR(", NTC_FAULT") : PSTR(""),
           fl & 0x18 ? PSTR(", BAT/THERM") : PSTR(""), (r0a >> 5) & 1);
      else pf(F(" MP2733 nao respondeu"));
    } else pf(F(" MP2733 ausente"));
    uint16_t vc, soc;
    if ((tem & (b ? TEM_MAX2 : TEM_MAX1)) && le16(MAX_ADDR, 0x02, vc) && le16(MAX_ADDR, 0x04, soc)) {
      pf(F("  MAX17048 ")); pfl(vc * 0.078125f, 0); pf(F(" mV ")); pfl((soc >> 8) + (soc & 0xFF) / 256.0f, 1); pf(F("%%"));
    } else pf(F("  MAX17048 ausente"));
    pf(F("\n"));
  }
  float v1, v2, s1, s2, s3;
  if ((tem & TEM_INA2) && muxCanal(CH_INA2) && inaBus(INA2_ADDR, 1, v1) && inaBus(INA2_ADDR, 2, v2) && inaShunt(INA2_ADDR, 1, s1)
      && inaShunt(INA2_ADDR, 2, s2) && inaShunt(INA2_ADDR, 3, s3)) {
    pf(F("  13v8=")); pfl(v1, 2); pf(F("V/")); pfl(s1 / 1000.0f / SHUNT_OHM, 3);
    pf(F("A  5v=")); pfl(v2, 2); pf(F("V/")); pfl(s2 / 1000.0f / SHUNT_OHM, 3);
    pf(F("A  (INA 0x41)  SP3 shunt=")); pfl(s3, 2); pf(F(" mV\n"));
  } else pf(F("  INA3221 0x41 (13V8/5V) ausente\n"));
  if ((tem & TEM_INA1) && muxCanal(CH_INA1) && inaShunt(INA1_ADDR, 1, s1) && inaShunt(INA1_ADDR, 2, s2) && inaShunt(INA1_ADDR, 3, s3)) {
    pf(F("  paineis (INA 0x40, IN- no GND; satura em 163,8 mV): SP1=")); pfl(s1, 2); pf(F(" SP2=")); pfl(s2, 2);
    pf(F(" SP3=")); pfl(s3, 2); pf(F(" mV\n"));
  } else pf(F("  INA3221 0x40 (paineis) ausente\n"));
  muxDesliga();
  if ((tem & 0x7F) != 0x7F) epsInit(true);
}

// ---------------- decodificação do MP2733 (datasheet rev 1.1) ----------------
static void decodifica(const uint8_t *r, const bool *ok) {
#define B(reg, bit) ((r[reg] >> (bit)) & 1)
#define CAMPO(reg, hi, lo) ((r[reg] >> (lo)) & ((1 << ((hi) - (lo) + 1)) - 1))
  pf(F("\n-- Registradores crus\n"));
  for (uint8_t i = 0; i < 24; i++) {
    if (!ok[i]) { pf(F("  REG%02Xh = ?? (falha de leitura)\n"), i); continue; }
    pf(F("  REG%02Xh = 0x%02X  "), i, r[i]);
    for (int8_t k = 7; k >= 0; k--) Serial.print((r[i] >> k) & 1);
    Serial.println();
  }
  pf(F("\n-- Configuracao\n"));
  if (ok[0]) pf(F("  REG00 EN_HIZ=%d EN_LIM=%d IIN_LIM=%d mA\n"), B(0, 7), B(0, 6), 100 + 50 * CAMPO(0, 5, 0));
  if (ok[1]) pf(F("  REG01 VIN_MIN=%d mV\n"), 3700 + 100 * CAMPO(1, 6, 0));
  if (ok[2]) pf(F("  REG02 tSM_DLY=%d NTC_TYPE=%S EN_OTG_NTC=%d EN_CHG_NTC=%d TJ_REG=%dC AICO=%d\n"), B(2, 7),
                B(2, 6) ? PSTR("JEITA") : PSTR("padrao"), B(2, 5), B(2, 4), 60 + 20 * CAMPO(2, 3, 2), B(2, 0));
  if (ok[3]) pf(F("  REG03 ADC_START=%d ADC_RATE=%d VOTG=%d mV IOTG_cod=%d\n"), B(3, 7), B(3, 6), 4800 + 100 * CAMPO(3, 5, 3), CAMPO(3, 2, 0));
  if (ok[4]) pf(F("  REG04 BAT_LOADEN=%d STAT_EN=%d CHG_CONFIG=%d%d (01=carga ligada) VSYS_MIN_cod=%d VTRACK=%d\n"),
                B(4, 7), B(4, 6), B(4, 5), B(4, 4), CAMPO(4, 3, 1), B(4, 0) ? 150 : 100);
  if (ok[5]) pf(F("  REG05 VBATT_PRE=%S ICC=%d mA\n"), B(5, 7) ? PSTR("3.0V") : PSTR("2.8V"), 320 + 40 * CAMPO(5, 6, 0));
  if (ok[6]) pf(F("  REG06 IPRE=%d mA ITERM=%d mA\n"), 150 + 40 * CAMPO(6, 7, 4), 120 + 40 * CAMPO(6, 3, 0));
  if (ok[7]) pf(F("  REG07 VBATT_REG=%d mV VRECH=%d mV\n"), 3400 + 10 * CAMPO(7, 7, 1), B(7, 0) ? 200 : 100);
  if (ok[8]) pf(F("  REG08 EN_TERM=%d EN_ADC_DSG=%d WATCHDOG=%ds EN_TIMER=%d\n"), B(8, 7), B(8, 6), CAMPO(8, 5, 4) ? 20 << CAMPO(8, 5, 4) : 0, B(8, 0));
  if (ok[10]) pf(F("  REG0A BATTFET_DIS=%d%S SYSRST_SEL=%d tDISC_H_cod=%d tDISC_L_cod=%d\n"), B(10, 5),
                 B(10, 5) ? PSTR(" (BATTFET FORCADO DESLIGADO)") : PSTR(" (liberado)"), B(10, 4), CAMPO(10, 3, 2), CAMPO(10, 1, 0));
  pf(F("\n-- Status / falhas\n"));
  if (ok[12]) pf(F("  REG0C VIN_STAT=%d (0=sem entrada) CHG_STAT=%S NTC_FLOAT=%d THERM_STAT=%d VSYS_STAT=%d\n"),
                 CAMPO(12, 7, 5), chgTxt(r[12]), B(12, 2), B(12, 1), B(12, 0));
  if (ok[13]) pf(F("  REG0D WATCHDOG=%d OTG/BAT_UV=%d INPUT=%d THERM_SD=%d BAT_OVP=%d NTC=%d\n"),
                 B(13, 7), B(13, 6), B(13, 5), B(13, 4), B(13, 3), CAMPO(13, 2, 0));
  pf(F("  (falhas sao 'latched': esta leitura limpou; leia de novo para ver se persistem)\n"));
  if (ok[20]) pf(F("  REG14 VINPPM=%d IINPPM=%d IIN_DPM=%d mA\n"), B(20, 7), B(20, 6), 100 + 50 * CAMPO(20, 5, 0));
  if (ok[23]) pf(F("  REG17 SAFETY_TIMER=%d\n"), B(23, 7));
  pf(F("\n-- ADCs (so valem depois do comando 'a')\n  VBATT=%u mV VSYS=%u mV VIN=%u mV ICHG="), 20u * r[14], 20u * r[15], 60u * r[17]);
  pfl(17.5f * r[18], 0); pf(F(" mA IIN=")); pfl(13.3f * r[19], 0); pf(F(" mA NTC=")); pfl(0.392f * r[16], 1); pf(F("%%\n"));

  pf(F("\n-- O que pode estar segurando o BATTFET / a carga\n"));
  if (ok[10] && B(10, 5)) pf(F("  * BATTFET_DIS=1: desligado pelo I2C (ship mode). Comando 'f' religa.\n"));
  if (ok[10] && !B(10, 4)) pf(F("  * SYSRST_SEL=0: o pino DISC controla o ship mode.\n"));
  if (ok[13] && B(13, 4)) pf(F("  * THERMAL_SHUTDOWN\n"));
  if (ok[13] && B(13, 3)) pf(F("  * BAT_FAULT: sobretensao na bateria\n"));
  if (ok[13] && B(13, 6)) pf(F("  * OTG_FAULT: inclui subtensao da bateria\n"));
  if (ok[13] && CAMPO(13, 2, 0)) pf(F("  * NTC fora da faixa: a carga fica suspensa (confira o termistor no J3)\n"));
  if (ok[12] && CAMPO(12, 7, 5) && CAMPO(12, 4, 3) == 0)
    pf(F("  * entrada presente e nao carrega: /CE (pino 18) esta sem ligacao no esquematico; ligue ao GND\n"));
  if (ok[20] && B(20, 7)) pf(F("  * VINPPM: a entrada caiu ate o VIN_MIN (3,7 V) e a corrente foi reduzida\n"));
#undef B
#undef CAMPO
}

static void dumpMp(uint8_t b) {
  if (!muxCanal(b) || !existe(MP_ADDR)) { pf(F("\nMP2733 bat%d nao responde\n"), b + 1); muxDesliga(); return; }
  uint8_t r[24]; bool ok[24];
  for (uint8_t i = 0; i < 24; i++) { r[i] = 0; ok[i] = le(i, r[i]); }
  muxDesliga();
  pf(F("\n========== MP2733 bateria %d (MUX canal %d)\n"), b + 1, b);
  decodifica(r, ok);
}

static void adcOneShot(uint8_t b) {
  if (!muxCanal(b)) return;
  uint8_t r8, r3;
  if (le(0x08, r8) && le(0x03, r3)) {
    escreve(0x08, r8 | 0x40);
    escreve(0x03, (r3 & ~0x40) | 0x80);
    uint8_t v = 0x80; uint32_t t0 = millis();
    while ((v & 0x80) && millis() - t0 < 1000) { delay(10); if (!le(0x03, v)) break; }
    escreve(0x08, r8 & ~0x08);
  }
  muxDesliga();
  dumpMp(b);
}

static void lista(uint8_t canal) {
  if (canal == 0xFF) pf(F("  principal:")); else pf(F("  canal %d:  "), canal);
  uint8_t n = 0;
  for (uint8_t a = 1; a < 0x78; a++) if (existe(a)) { pf(F(" 0x%02X"), a); n++; }
  pf(n ? F("\n") : F(" (nada)\n"));
}

static void varre() {
  Wire.end(); pinMode(SDA, INPUT); pinMode(SCL, INPUT); delay(2);
  uint8_t sda = digitalRead(SDA), scl = digitalRead(SCL);
  pf(F("\n== Varredura I2C (A4=SDA, A5=SCL)\n  linhas em repouso: SDA=%d SCL=%d%S\n"), sda, scl,
     sda && scl ? PSTR("") : PSTR("  <- em 0: EPS sem 5 V (os pull-ups sao do 5 V dela) ou fio errado"));
  iniciaI2C();
  bool temMux = existe(MUX_ADDR);
  if (temMux) muxDesliga();
  lista(0xFF);
  if (!temMux) { pf(F("  MUX 0x70 nao respondeu\n")); return; }
  for (uint8_t c = 0; c < 8; c++) { muxCanal(c); lista(c); }
  muxDesliga();
  pf(F("  esperado: canal 0/1 = 0x36 0x4B, canal 2 = 0x40, canal 3 = 0x41\n"));
}

// Passo "ler Fault e Status do IC1 com VIN = 0 V": roda no boot ANTES de configurar o MP2733 (a configuração do
// OBC grava BATTFET_DIS = 0 e apagaria a evidência). O REG0Dh é "latched": a 1ª leitura mostra o que aconteceu
// desde a última leitura, a 2ª mostra o que continua ativo agora.
static void verificaFalhas(uint8_t b) {
  if (!muxCanal(b) || !existe(MP_ADDR)) { pf(F("\n[FALHAS] Battery Controller %d (canal %d): MP2733 nao responde\n"), b + 1, b); muxDesliga(); return; }
  uint8_t f1 = 0, f2 = 0, st = 0, r0a = 0, r04 = 0, r17 = 0;
  bool ok = le(0x0D, f1) & le(0x0D, f2) & le(0x0C, st) & le(0x0A, r0a) & le(0x04, r04) & le(0x17, r17);
  muxDesliga();
  pf(F("\n[FALHAS] Battery Controller %d, IC1 MP2733 (canal %d)%S\n"), b + 1, b, ok ? PSTR("") : PSTR(" - LEITURA INCOMPLETA"));
  pf(F("  FAULT REG0Dh: 1a leitura (latched) = 0x%02X, 2a (agora) = 0x%02X   STATUS REG0Ch = 0x%02X   REG0Ah = 0x%02X\n"), f1, f2, st, r0a);
  uint8_t f = f1 | f2, bloqueia = 0;
  if (f & 0x10) { pf(F("  BLOQUEIA: THERMAL_SHUTDOWN (desliga o conversor e o BATTFET)%S\n"), f2 & 0x10 ? PSTR(" - ATIVO") : PSTR(" - ja passou")); bloqueia++; }
  if (f & 0x40) { pf(F("  BLOQUEIA: OTG_FAULT = bateria em subtensao/VIN overload (BATTFET nao liga abaixo do UVLO ~2,55 V)%S\n"), f2 & 0x40 ? PSTR(" - ATIVO") : PSTR(" - ja passou")); bloqueia++; }
  if (r0a & 0x20) { pf(F("  BLOQUEIA: BATTFET_DIS = 1 (REG0Ah bit 5): BATTFET desligado pelo I2C (ship mode)\n")); bloqueia++; }
  if (f & 0x08) pf(F("  falha: BAT_FAULT (sobretensao da bateria)%S\n"), f2 & 0x08 ? PSTR(" - ATIVO") : PSTR(""));
  if (f & 0x07) pf(F("  falha: NTC = %d (5 cold, 6 hot, 2 warm, 3 cool): so suspende a carga, nao o BATTFET\n"), (f2 ? f2 : f1) & 7);
  if (f & 0x80) pf(F("  info: WATCHDOG_FAULT (registradores voltaram ao padrao; nao mexe no BATTFET)\n"));
  if (f & 0x20) pf(F("  info: INPUT_FAULT = sem entrada: ESPERADO com VIN = 0 V\n"));
  if (!(r0a & 0x10)) pf(F("  atencao: SYSRST_SEL = 0, o pino DISC controla o ship mode\n"));
  if (!(st & 1)) pf(F("  info: VSYS_STAT = 0 (bateria abaixo do VSYS_MIN)\n"));
  pf(bloqueia ? F("  => o proprio CI esta bloqueando o BATTFET (acima)\n")
              : F("  => nenhuma falha do CI bloqueando o BATTFET: procure fora do CI (pino DISC, VREF, solda, curto no SYS)\n"));
}

// Medida curta (comando m): ADC one-shot nos dois MP2733 e uma linha por bateria. Para acompanhar a fonte variando.
static void medida() {
  pf(F("[%7lu ms]"), millis());
  for (uint8_t b = 0; b < 2; b++) {
    if (!muxCanal(b) || !existe(MP_ADDR)) { pf(F("  bat%d: SEM I2C"), b + 1); continue; }
    uint8_t r8 = 0, r3 = 0, st = 0, fl = 0, ra = 0, vb = 0, vs = 0, vi = 0, ic = 0, ii = 0;
    if (le(0x08, r8) && le(0x03, r3)) {
      escreve(0x08, r8 | 0x40);
      escreve(0x03, (r3 & ~0x40) | 0x80);
      uint8_t v = 0x80; uint32_t t0 = millis();
      while ((v & 0x80) && millis() - t0 < 300) { delay(5); if (!le(0x03, v)) break; }
      escreve(0x08, r8 & ~0x08);
    }
    le(0x0C, st); le(0x0D, fl); le(0x0A, ra); le(0x0E, vb); le(0x0F, vs); le(0x11, vi); le(0x12, ic); le(0x13, ii);
    pf(F("  bat%d: VIN=%u VSYS=%u VBAT=%u mV IIN="), b + 1, 60u * vi, 20u * vs, 20u * vb); pfl(13.3f * ii, 0);
    pf(F(" ICHG=")); pfl(17.5f * ic, 0);
    pf(F(" mA ST=%02X FL=%02X BATTFET_DIS=%d"), st, fl, (ra >> 5) & 1);
  }
  muxDesliga();
  pf(F("\n"));
}

// Comando 'r': lê tudo direto, sem depender da detecção do boot (diagnóstico dos INAs que aparecem na
// varredura mas falham no setup). INA3221: shunt 40 uV/LSB, barramento 8 mV/LSB, ID do fabricante 0x5449.
static void leTudo() {
  pf(F("\n== Leitura direta (comando r) ==\n"));
  for (uint8_t b = 0; b < 2; b++) {
    pf(F("-- canal %d: MAX17048 0x36\n"), b);
    uint16_t vc, soc, cr, ver;
    if (muxCanal(b) && le16(MAX_ADDR, 0x02, vc) && le16(MAX_ADDR, 0x04, soc) && le16(MAX_ADDR, 0x16, cr) && le16(MAX_ADDR, 0x08, ver)) {
      pf(F("   VCELL=%u mV  SOC="), (uint16_t)((uint32_t)vc * 78125UL / 1000000UL)); pfl(soc / 256.0f, 1);
      pf(F(" %%  CRATE=")); pfl((int16_t)cr * 0.208f, 2); pf(F(" %%/h  VERSION=0x%04X\n"), ver);
    } else pf(F("   sem resposta\n"));
  }
  medida();
  const uint8_t ch[2] = { CH_INA1, CH_INA2 }, ad[2] = { INA1_ADDR, INA2_ADDR };
  for (uint8_t k = 0; k < 2; k++) {
    pf(F("-- canal %d: INA3221 0x%02X\n"), ch[k], ad[k]);
    if (!muxCanal(ch[k]) || !existe(ad[k])) { pf(F("   nao responde no I2C\n")); continue; }
    uint16_t cfg = 0, man = 0, die = 0;
    bool okc = le16(ad[k], 0x00, cfg), okm = le16(ad[k], 0xFE, man), okd = le16(ad[k], 0xFF, die);
    pf(F("   CONFIG=0x%04X%S  MANUF_ID=0x%04X%S  DIE_ID=0x%04X%S\n"), cfg, okc ? PSTR("") : PSTR("(falha)"),
       man, okm ? (man == 0x5449 ? PSTR(" (TI ok)") : PSTR(" (esperado 0x5449)")) : PSTR("(falha)"), die, okd ? PSTR("") : PSTR("(falha)"));
    for (uint8_t c = 1; c <= 3; c++) {
      uint16_t rs, rb;
      bool a = le16(ad[k], 2 * c - 1, rs), bb = le16(ad[k], 2 * c, rb);
      pf(F("   CH%d: shunt="), c);
      if (a) { pfl(((int16_t)rs >> 3) * 0.04f, 2); pf(F(" mV (0x%04X)"), rs); } else pf(F("falha"));
      pf(F("  bus="));
      if (bb) { pfl((rb >> 3) * 0.008f, 3); pf(F(" V (0x%04X)\n"), rb); } else pf(F("falha\n"));
    }
  }
  muxDesliga();
}

void setup() {
  Serial.begin(115200);
  pf(F("\n\nEPS no Arduino Nano (porte do eps.c do OBC) - comandos: v l s t a f w c\n"));
  iniciaI2C();
  varre();
  if (existe(MUX_ADDR)) { verificaFalhas(0); verificaFalhas(1); }  // antes de qualquer escrita no MP2733
  else pf(F("\n[FALHAS] MUX nao responde: sem o 5 V da EPS nao ha I2C (veja o comentario no topo)\n"));
  epsInit(true);
  epsLer();
}

void loop() {
  static uint32_t tKeep = 0, tLer = 0;
  if (Serial.available()) {
    char c = Serial.read();
    switch (c) {
      case '\r': case '\n': case ' ': break;
      case 'v': verificaFalhas(0); verificaFalhas(1); break;
      case 'm': medida(); break;
      case 'l': dumpMp(0); dumpMp(1); break;
      case 's': varre(); break;
      case 't': epsLer(); break;
      case 'a': adcOneShot(0); adcOneShot(1); break;
      case 'r': leTudo(); break;
      case 'c': periodico = !periodico; pf(periodico ? F("telemetria periodica LIGADA\n") : F("telemetria periodica desligada\n")); break;
      case 'f': case 'w':
        for (uint8_t b = 0; b < 2; b++) {
          uint8_t v;
          if (!muxCanal(b) || !existe(MP_ADDR)) continue;
          if (c == 'f' && le(0x0A, v)) { escreve(0x0A, v & ~0x20); pf(F("bat%d REG0A 0x%02X -> 0x%02X\n"), b + 1, v, v & ~0x20); }
          if (c == 'w' && le(0x08, v)) { escreve(0x08, v | 0x08); pf(F("bat%d watchdog reiniciado\n"), b + 1); }
        }
        muxDesliga(); break;
      default: pf(F("comando '%c' desconhecido: l s t a f w c\n"), c);
    }
  }
  if (millis() - tKeep >= KEEPALIVE_MS) {
    tKeep = millis();
    if ((tem & 0x1F) != 0x1F) epsInit(false);  // EPS ligada depois do Nano: acha e configura (antes so a telemetria fazia)
    epsKeepalive();
  }
  if (periodico && millis() - tLer >= LEITURA_MS) { tLer = millis(); epsLer(); }
}
