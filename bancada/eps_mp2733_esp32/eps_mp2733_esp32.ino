// Firmware da placa da EPS rodando num ESP32-WROOM-32 (DevKit) no lugar do STM32 do OBC.
// Porte do OBC/functionalCodes/stateMachineInVSCode/Core/Src/eps.c (+ drivers mp2733.c, max17048.c, ina3221.c):
// mesmos endereços, mesmos canais do MUX, mesma sequência init -> keepalive (5 s) -> leitura, mesma configuração
// do MP2733, com as mudanças abaixo. Conferido com o esquemático da EPS (Battery Controller, I2C Multiplexer,
// Voltage Sensor 1/2).
//
//   MUX PCA9548A 0x70 (A2..A0 = GND), no barramento SCL/SDA do J1 (pino 18 = SCL, pino 22 = SDA)
//     canal 0: Battery Controller 1 -> MP2733 0x4B + MAX17048 0x36
//     canal 1: Battery Controller 2 -> MP2733 0x4B + MAX17048 0x36
//     canal 2: Voltage Sensor 1 -> INA3221 0x40 (A0 = GND): SP1, SP2, SP3 (paineis)
//     canal 3: Voltage Sensor 2 -> INA3221 0x41 (A0 = 5V):  ch1 13V8P/13V8N, ch2 5VP/5VN (shunts de 4 mOhm), ch3 SP3
//
// Mudanças em relação ao OBC (pedidas ou erradas no OBC):
//   REG00 IIN_LIM 1000 mA (OBC: 1500 mA)            -> fonte de 3,7 V / 1 A
//   REG01 VIN_MIN 3,7 V   (OBC: 4,3 V)               -> fonte de 3,7 V
//   REG05 ICC 1000 mA = 0x11 (OBC: 0x19 = 1320 mA; o comentário do OBC dizia 1000 mA mas esqueceu o offset de 320 mA)
//   REG04 BAT_LOADEN = 0  (OBC: 1, liga uma carga que descarrega a bateria; o padrão do chip é 0)
//   INA3221 0x41: corrente com shunt de 4 mOhm (o driver do OBC assume 100 mOhm: lê 25x menos)
//   13V8 e 5V lidos no INA 0x41 (é ele que está nesses barramentos no esquemático; o OBC lia do 0x40, que está nos painéis)
//   keepalive também reaplica VIN_MIN (um POR do MP2733 volta para 4,3 V)
//
// Ligação: GPIO21 = SDA, GPIO22 = SCL, GND. O barramento da EPS tem pull-up de 10k para 5 V: use conversor de nível.
// Monitor serial 115200. Comandos: l (dump MP2733) s (varre I2C) t (telemetria agora) a (ADC do MP2733)
//                                  f (BATTFET_DIS=0) w (watchdog do MP2733) c (liga/desliga a telemetria periódica)
#include <Wire.h>

static const int PINO_SDA = 21, PINO_SCL = 22;
static const uint32_t I2C_HZ = 100000;

static const uint8_t MUX_ADDR = 0x70, MP_ADDR = 0x4B, MAX_ADDR = 0x36, INA1_ADDR = 0x40, INA2_ADDR = 0x41;
static const uint8_t CH_BAT1 = 0, CH_BAT2 = 1, CH_INA1 = 2, CH_INA2 = 3;
static const float SHUNT_OHM = 0.004f;              // R_SHUNT1/2 = PU2512FKM130R004L

static const uint32_t KEEPALIVE_MS = 5000;           // EPS_KEEPALIVE_MS do OBC
static const uint32_t LEITURA_MS = 10000;            // OBC: 60 s em voo, 10 s na variante de bancada

// Bits de presença (iguais ao eps.h)
enum { TEM_MUX = 1, TEM_MP1 = 2, TEM_MP2 = 4, TEM_MAX1 = 8, TEM_MAX2 = 16, TEM_INA1 = 32, TEM_INA2 = 64 };
static uint8_t tem = 0;
static bool periodico = true;

// Configuração do MP2733: a mesma tabela do MP2733_Init() do OBC, com as mudanças do cabeçalho.
struct RegCfg { uint8_t reg, valor; const char *nota; };
static const RegCfg MP_CFG[] = {
  { 0x00, 0x52, "EN_LIM=1, IIN_LIM=1000 mA" },
  { 0x01, 0x00, "VIN_MIN=3700 mV" },
  { 0x02, 0xD9, "tSM_DLY 10s, NTC JEITA, NTC de carga ligado, TJ_REG 100C, AICO ligado" },
  { 0x03, 0x10, "ADC parado, OTG 5.0 V / 0.5 A" },
  { 0x04, 0x5B, "BAT_LOADEN=0, STAT_EN=1, carga habilitada, VSYS_MIN 3.6 V" },
  { 0x05, 0x91, "VBATT_PRE 3.0 V, ICC 1000 mA" },
  { 0x06, 0x22, "IPRE 230 mA, ITERM 200 mA" },
  { 0x07, 0xA0, "VBATT_REG 4.2 V" },
  { 0x08, 0x95, "EN_TERM, watchdog 40 s, timer 12 h" },
  { 0x0A, 0x58, "BATTFET liberado, SYSRST_SEL=1, tDISC_H 4 s, tDISC_L 8 s" },
  { 0x0B, 0xC0, "INT mask padrao" },
  { 0x15, 0xE0, "DPM mask padrao" },
  { 0x16, 0xEE, "JEITA padrao" },
};
// Limites reaplicados no keepalive (mp_limites() do OBC + VIN_MIN): {reg, máscara, valor}
static const uint8_t MP_LIMITES[][3] = { { 0x00, 0x7F, 0x52 & 0x7F }, { 0x05, 0x7F, 0x11 }, { 0x01, 0x7F, 0x00 } };

// ---------------- I2C ----------------
static bool existe(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
static bool mux(uint8_t v) { Wire.beginTransmission(MUX_ADDR); Wire.write(v); return Wire.endTransmission() == 0; }
static bool muxCanal(uint8_t ch) { return mux((uint8_t)(1u << ch)); }
static void muxDesliga() { mux(0); }

static bool le8(uint8_t a, uint8_t reg, uint8_t &v) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom((int)a, 1) != 1) return false;
  v = Wire.read(); return true;
}
static bool escreve8(uint8_t a, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(v); return Wire.endTransmission() == 0;
}
static bool le16(uint8_t a, uint8_t reg, uint16_t &v) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom((int)a, 2) != 2) return false;
  v = (uint16_t)(Wire.read() << 8); v |= Wire.read(); return true;
}
static bool escreve16(uint8_t a, uint8_t reg, uint16_t v) {  // ponteiro + valor na mesma transação (INA3221/MAX17048)
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(v >> 8); Wire.write(v & 0xFF); return Wire.endTransmission() == 0;
}
static bool le(uint8_t reg, uint8_t &v) { return le8(MP_ADDR, reg, v); }
static bool escreve(uint8_t reg, uint8_t v) { return escreve8(MP_ADDR, reg, v); }

// ---------------- MP2733 (mp_setup / mp_limites do OBC) ----------------
static void mpLimites(bool avisa) {
  for (auto &l : MP_LIMITES) {
    uint8_t v;
    if (!le(l[0], v)) continue;
    uint8_t novo = (uint8_t)((v & ~l[1]) | (l[2] & l[1]));
    if (novo != v) {
      escreve(l[0], novo);
      if (avisa) Serial.printf("[%7lus] keepalive: REG%02Xh 0x%02X -> 0x%02X%s\n", millis() / 1000, l[0], v, novo,
                               l[0] == 0x01 ? " (VIN_MIN tinha voltado para o padrao: MP2733 reiniciou?)" : "");
    }
  }
}

static bool mpSetup(int b) {
  if (!existe(MP_ADDR)) return false;
  uint8_t st;
  if (!le(0x0C, st)) return false;                 // MP2733_GetStatus()
  bool ok = true;
  for (auto &c : MP_CFG) ok &= escreve(c.reg, c.valor);  // MP2733_WriteConfig()
  mpLimites(false);
  // confere o que ficou gravado
  int erros = 0;
  for (auto &c : MP_CFG) {
    uint8_t v; if (c.reg == 0x15) continue;        // bit 7 do REG15 é só leitura
    if (!le(c.reg, v) || v != c.valor) { erros++; Serial.printf("  MP2733 bat%d: REG%02Xh gravei 0x%02X, li 0x%02X\n", b + 1, c.reg, c.valor, v); }
  }
  Serial.printf("  MP2733 bat%d configurado%s (IIN_LIM 1 A, VIN_MIN 3,7 V, ICC 1 A, VBATT_REG 4,2 V)\n", b + 1, erros ? " COM DIFERENCAS" : "");
  return ok;
}

// ---------------- MAX17048 ----------------
static bool maxSetup() {
  uint16_t versao;
  if (!existe(MAX_ADDR)) return false;
  delay(10);
  return le16(MAX_ADDR, 0x08, versao);
}

// ---------------- INA3221 (ina_setup do OBC) ----------------
static bool inaSetup(uint8_t addr) {
  if (!existe(addr)) return false;
  escreve16(addr, 0x00, 0x8000);  // reset
  delay(10);
  // CH1|CH2|CH3, AVG 1, bus 1,1 ms, shunt 1,1 ms, shunt+bus contínuo = INA3221_default_config()
  return escreve16(addr, 0x00, 0x7000 | (4 << 6) | (4 << 3) | 7);
}
static bool inaBus(uint8_t addr, int ch, float &v) {
  uint16_t r; if (!le16(addr, (uint8_t)(2 * ch), r)) return false;
  v = (r >> 3) * 0.008f; return true;              // 8 mV/LSB, medida no IN-
}
static bool inaShunt(uint8_t addr, int ch, float &mv) {
  uint16_t r; if (!le16(addr, (uint8_t)(2 * ch - 1), r)) return false;
  mv = ((int16_t)r >> 3) * 0.04f; return true;     // 40 uV/LSB
}

// ---------------- eps_init / eps_keepalive / eps_ler ----------------
static void epsInit(bool avisa) {
  if (!(tem & TEM_MUX)) {
    if (!existe(MUX_ADDR)) { if (avisa) Serial.println("  MUX 0x70 nao responde"); return; }
    tem |= TEM_MUX;
  }
  for (int b = 0; b < 2; b++) {
    uint8_t bitMp = b ? TEM_MP2 : TEM_MP1, bitMax = b ? TEM_MAX2 : TEM_MAX1;
    if ((tem & bitMp) && (tem & bitMax)) continue;
    if (!muxCanal(b ? CH_BAT2 : CH_BAT1)) continue;
    if (!(tem & bitMp) && mpSetup(b)) tem |= bitMp;
    if (!(tem & bitMax) && maxSetup()) tem |= bitMax;
  }
  if (!(tem & TEM_INA1) && muxCanal(CH_INA1) && inaSetup(INA1_ADDR)) tem |= TEM_INA1;
  if (!(tem & TEM_INA2) && muxCanal(CH_INA2) && inaSetup(INA2_ADDR)) tem |= TEM_INA2;
  muxDesliga();
  if (avisa) Serial.printf("eps presentes=0x%02X mux=%d mp1=%d mp2=%d max1=%d max2=%d ina1=%d ina2=%d\n", tem, !!(tem & TEM_MUX),
                           !!(tem & TEM_MP1), !!(tem & TEM_MP2), !!(tem & TEM_MAX1), !!(tem & TEM_MAX2), !!(tem & TEM_INA1), !!(tem & TEM_INA2));
}

static void epsKeepalive() {
  if (!(tem & TEM_MUX)) return;
  if ((tem & TEM_MP1) && muxCanal(CH_BAT1)) mpLimites(true);
  if ((tem & TEM_MP2) && muxCanal(CH_BAT2)) mpLimites(true);
  muxDesliga();
}

static const char *chgTxt(uint8_t st) {
  static const char *t[] = { "nao carregando", "trickle", "corrente constante", "completa" };
  return t[(st >> 3) & 3];
}

static void epsLer() {
  if (!(tem & TEM_MUX)) { epsInit(false); if (!(tem & TEM_MUX)) { Serial.println("tm: EPS nao responde (MUX 0x70)"); return; } }
  Serial.printf("\n[%7lus] tm\n", millis() / 1000);
  for (int b = 0; b < 2; b++) {
    if (!muxCanal(b ? CH_BAT2 : CH_BAT1)) continue;
    Serial.printf("  bat%d:", b + 1);
    if (tem & (b ? TEM_MP2 : TEM_MP1)) {
      mpLimites(true);
      uint8_t st = 0, fl = 0, r0a = 0;
      bool ok = le(0x0C, st) & le(0x0D, fl) & le(0x0A, r0a);
      if (ok) Serial.printf(" chg=%02X/%02X (%s%s%s%s%s) BATTFET_DIS=%d", st, fl, chgTxt(st), (st >> 5) ? ", com entrada" : ", sem entrada",
                            fl & 0x20 ? ", INPUT_FAULT" : "", fl & 0x07 ? ", NTC_FAULT" : "", fl & 0x18 ? ", BAT/THERM" : "", (r0a >> 5) & 1);
      else Serial.print(" MP2733 nao respondeu");
    } else Serial.print(" MP2733 ausente");
    if (tem & (b ? TEM_MAX2 : TEM_MAX1)) {
      uint16_t vc, soc;
      if (le16(MAX_ADDR, 0x02, vc) && le16(MAX_ADDR, 0x04, soc))
        Serial.printf("  MAX17048 %.0f mV %.1f%%", vc * 0.078125f, (soc >> 8) + (soc & 0xFF) / 256.0f);
    } else Serial.print("  MAX17048 ausente");
    Serial.println();
  }
  if ((tem & TEM_INA2) && muxCanal(CH_INA2)) {
    float v1, v2, s1, s2, v3;
    if (inaBus(INA2_ADDR, 1, v1) && inaBus(INA2_ADDR, 2, v2) && inaShunt(INA2_ADDR, 1, s1) && inaShunt(INA2_ADDR, 2, s2))
      Serial.printf("  13v8=%.2fV/%.3fA  5v=%.2fV/%.3fA  (INA 0x41, shunt 4 mOhm)\n", v1, s1 / 1000.0f / SHUNT_OHM, v2, s2 / 1000.0f / SHUNT_OHM);
    if (inaShunt(INA2_ADDR, 3, v3)) Serial.printf("  SP3 (INA 0x41 ch3) shunt=%.2f mV\n", v3);
  } else Serial.println("  INA3221 0x41 (13V8/5V) ausente");
  if ((tem & TEM_INA1) && muxCanal(CH_INA1)) {
    float sp[3];
    bool ok = true;
    for (int c = 0; c < 3; c++) ok &= inaShunt(INA1_ADDR, c + 1, sp[c]);
    if (ok) Serial.printf("  paineis (INA 0x40, entre IN+ e IN- = GND): SP1=%.2f SP2=%.2f SP3=%.2f mV (satura em 163,8 mV)\n", sp[0], sp[1], sp[2]);
  } else Serial.println("  INA3221 0x40 (paineis) ausente");
  muxDesliga();
  if ((tem & 0x7F) != 0x7F) epsInit(true);  // tenta achar o que faltou (como o OBC)
}

// ---------------- decodificação do MP2733 (datasheet rev 1.1) ----------------
static const char *nomeReg[24] = {
  "Input Current Limit", "Input Voltage Regulation", "NTC Config / Thermal Reg", "ADC Control / OTG",
  "Charge Control / VSYS", "Charge Current", "Pre-charge / Termination", "Charge Voltage",
  "Timer Config", "Bandgap", "BATTFET Config", "INT Mask / USB Detect",
  "STATUS", "FAULT", "ADC VBATT", "ADC VSYS", "ADC NTC", "ADC VIN", "ADC ICHG", "ADC IIN",
  "Power Mgmt Status", "DPM Mask", "JEITA Config", "Safety Timer Status" };

static void bin8(uint8_t v, char *s) { for (int i = 0; i < 8; i++) s[i] = (v >> (7 - i)) & 1 ? '1' : '0'; s[8] = 0; }

static void decodifica(const uint8_t *r, const bool *ok) {
  auto B = [&](int reg, int bit) { return (r[reg] >> bit) & 1; };
  auto CAMPO = [&](int reg, int hi, int lo) { return (r[reg] >> lo) & ((1 << (hi - lo + 1)) - 1); };

  Serial.println("\n-- Registradores crus");
  for (int i = 0; i < 24; i++) {
    char b[9];
    if (ok[i]) { bin8(r[i], b); Serial.printf("  REG%02Xh = 0x%02X  %s  %s\n", i, r[i], b, nomeReg[i]); }
    else Serial.printf("  REG%02Xh = ????  (falha de leitura)  %s\n", i, nomeReg[i]);
  }

  Serial.println("\n-- Configuracao");
  if (ok[0x00]) Serial.printf("  REG00 EN_HIZ=%d%s  EN_LIM=%d  IIN_LIM=%d mA\n", B(0, 7), B(0, 7) ? " (Hi-Z: conversor DC/DC desligado)" : "",
                              B(0, 6), 100 + 50 * CAMPO(0, 5, 0));
  if (ok[0x01]) Serial.printf("  REG01 VIN_MIN=%d mV\n", 3700 + 100 * CAMPO(1, 6, 0));
  if (ok[0x02]) { static const int tj[] = { 60, 80, 100, 120 };
    Serial.printf("  REG02 tSM_DLY=%s NTC_TYPE=%s EN_OTG_NTC=%d EN_CHG_NTC=%d TJ_REG=%dC NTC_OPTION=%s AICO_EN=%d\n",
                  B(2, 7) ? "10s" : "0s", B(2, 6) ? "JEITA" : "padrao", B(2, 5), B(2, 4), tj[CAMPO(2, 3, 2)], B(2, 1) ? "PCB" : "bateria", B(2, 0)); }
  if (ok[0x03]) { static const char *otg[] = { "0.5", "0.8", "1.1", "1.5", "1.8", "2.1", "2.4", "3.0" };
    Serial.printf("  REG03 ADC_START=%d ADC_RATE=%s VOTG=%d mV IOTG=%s A\n", B(3, 7), B(3, 6) ? "continuo" : "one-shot",
                  4800 + 100 * CAMPO(3, 5, 3), otg[CAMPO(3, 2, 0)]); }
  if (ok[0x04]) { static const char *cfg[] = { "00 carga DESLIGADA", "01 carga ligada", "10 reservado", "11 OTG" };
    static const int vs[] = { 3000, 3150, 3300, 3450, 3525, 3600, 3675, 3750 };
    Serial.printf("  REG04 BAT_LOADEN=%d STAT_EN=%d CHG_CONFIG=%s VSYS_MIN=%d mV VTRACK=%d mV\n", B(4, 7), B(4, 6), cfg[CAMPO(4, 5, 4)],
                  vs[CAMPO(4, 3, 1)], B(4, 0) ? 150 : 100); }
  if (ok[0x05]) Serial.printf("  REG05 VBATT_PRE=%s ICC=%d mA\n", B(5, 7) ? "3.0V" : "2.8V", 320 + 40 * CAMPO(5, 6, 0));
  if (ok[0x06]) Serial.printf("  REG06 IPRE=%d mA ITERM=%d mA\n", 150 + 40 * CAMPO(6, 7, 4), 120 + 40 * CAMPO(6, 3, 0));
  if (ok[0x07]) Serial.printf("  REG07 VBATT_REG=%d mV VRECH=%d mV\n", 3400 + 10 * CAMPO(7, 7, 1), B(7, 0) ? 200 : 100);
  if (ok[0x08]) { static const char *wd[] = { "desligado", "40s", "80s", "160s" }; static const char *tm[] = { "5h", "8h", "12h", "20h" };
    Serial.printf("  REG08 EN_TERM=%d EN_ADC_DSG=%d WATCHDOG=%s WD_RESET=%d CHG_TMR=%s EN_TIMER=%d\n", B(8, 7), B(8, 6), wd[CAMPO(8, 5, 4)],
                  B(8, 3), tm[CAMPO(8, 2, 1)], B(8, 0)); }
  if (ok[0x09]) Serial.printf("  REG09 BG_EN=%d (%s)\n", B(9, 3), B(9, 3) ? "bandgap desabilitado" : "habilitado");
  if (ok[0x0A]) { static const char *h[] = { "0.5s", "2s", "4s", "8s" }; static const char *l[] = { "8s", "10s", "12s", "16s" };
    Serial.printf("  REG0A SW_FREQ=%s TMR2X_EN=%d BATTFET_DIS=%d%s SYSRST_SEL=%s tDISC_H=%s tDISC_L=%s\n", B(10, 7) ? "1MHz" : "1.35MHz", B(10, 6),
                  B(10, 5), B(10, 5) ? " (BATTFET FORCADO DESLIGADO)" : " (BATTFET liberado)", B(10, 4) ? "1 software" : "0 hardware (DISC = ship mode)",
                  h[CAMPO(10, 3, 2)], l[CAMPO(10, 1, 0)]); }
  if (ok[0x0B]) Serial.printf("  REG0B INT_MASK=%d%d USB_DET_EN=%d USB_FAST_CHG=%d\n", B(11, 7), B(11, 6), B(11, 5), CAMPO(11, 2, 1));

  Serial.println("\n-- Status / falhas");
  if (ok[0x0C]) { static const char *vin[] = { "sem entrada", "adaptador desconhecido", "Apple 1.0A", "Apple 2.1A", "Apple 2.4A", "SDP", "CDP", "DCP" };
    static const char *chg[] = { "nao carregando", "trickle", "corrente constante", "carga completa" };
    Serial.printf("  REG0C VIN_STAT=%s CHG_STAT=%s NTC_FLOAT=%d THERM_STAT=%d VSYS_STAT=%d (%s)\n", vin[CAMPO(12, 7, 5)], chg[CAMPO(12, 4, 3)],
                  B(12, 2), B(12, 1), B(12, 0), B(12, 0) ? "BAT > VSYS_MIN" : "BAT < VSYS_MIN, SYS regulado no minimo"); }
  if (ok[0x0D]) { int ntc = CAMPO(13, 2, 0);
    const char *n = ntc == 0 ? "normal" : ntc == 2 ? "warm" : ntc == 3 ? "cool" : ntc == 5 ? "COLD" : ntc == 6 ? "HOT" : "reservado";
    Serial.printf("  REG0D WATCHDOG_FAULT=%d OTG_FAULT=%d INPUT_FAULT=%d THERMAL_SHUTDOWN=%d BAT_FAULT=%d NTC_FAULT=%s\n",
                  B(13, 7), B(13, 6), B(13, 5), B(13, 4), B(13, 3), n);
    Serial.println("        (as falhas sao 'latched': a leitura acima ja limpou; leia de novo para ver se persistem)"); }
  if (ok[0x14]) Serial.printf("  REG14 VINPPM=%d IINPPM=%d IIN_DPM=%d mA\n", B(20, 7), B(20, 6), 100 + 50 * CAMPO(20, 5, 0));
  if (ok[0x15]) Serial.printf("  REG15 AICO_STAT=%d\n", B(21, 7));
  if (ok[0x17]) Serial.printf("  REG17 SAFETY_TIMER=%d%s FAST_CHARGE_ADAPTER=%d OTG=%d\n", B(23, 7), B(23, 7) ? " (expirou)" : "", B(23, 6), B(23, 5));

  Serial.println("\n-- ADCs (valem so depois de uma conversao: comando 'a' quando so a bateria esta ligada)");
  if (ok[0x0E]) Serial.printf("  VBATT=%d mV", 20 * r[0x0E]);
  if (ok[0x0F]) Serial.printf("  VSYS=%d mV", 20 * r[0x0F]);
  if (ok[0x10]) Serial.printf("  NTC=%.1f%%", 0.392 * r[0x10]);
  if (ok[0x11]) Serial.printf("  VIN=%d mV", 60 * r[0x11]);
  if (ok[0x12]) Serial.printf("  ICHG=%.0f mA", 17.5 * r[0x12]);
  if (ok[0x13]) Serial.printf("  IIN=%.0f mA", 13.3 * r[0x13]);
  Serial.println();

  // ---------- leitura para o passo 2 (só bateria, VIN = 0) ----------
  Serial.println("\n-- O que pode estar segurando o BATTFET desligado");
  int motivos = 0;
  if (ok[0x0A] && B(10, 5)) { Serial.println("  * BATTFET_DIS=1 (REG0Ah bit 5): o BATTFET foi desligado pelo I2C (ship mode). Comando 'f' religa."); motivos++; }
  if (ok[0x0A] && !B(10, 4)) { Serial.println("  * SYSRST_SEL=0: o pino DISC controla o ship mode. DISC baixo por mais que tDISC_L desliga o BATTFET."); motivos++; }
  if (ok[0x0A] && B(10, 4)) Serial.println("  - SYSRST_SEL=1: DISC em 0 por mais que tDISC_L desliga o BATTFET so por tDISC_H e religa. Se o DISC estiver\n"
                                           "    preso em 0 na placa, ele fica ciclando: meça o pino DISC (pino 22) - tem que ficar em nivel alto.");
  if (ok[0x0D] && B(13, 4)) { Serial.println("  * THERMAL_SHUTDOWN=1: desliga o conversor e o BATTFET."); motivos++; }
  if (ok[0x0D] && B(13, 3)) { Serial.println("  * BAT_FAULT=1: sobretensao na bateria."); motivos++; }
  if (ok[0x0D] && B(13, 6)) { Serial.println("  * OTG_FAULT=1: inclui subtensao da bateria (VBATT abaixo do UVLO -> BATTFET nao liga)."); motivos++; }
  if (ok[0x0C] && !B(12, 0)) Serial.println("  - VSYS_STAT=0: BAT < VSYS_MIN (sem entrada isso indica bateria baixa ou SYS sem bateria).");
  if (ok[0x00] && B(0, 7)) Serial.println("  - EN_HIZ=1: so desliga o DC/DC (entrada), nao o BATTFET.");
  if (ok[0x0D] && B(13, 7)) Serial.println("  - WATCHDOG_FAULT=1: registradores com 'Reset by WTD' voltaram ao padrao (BATTFET_DIS nao e resetado pelo WTD).");
  if (!motivos) Serial.println("  Nenhum bit de falha ou de desabilitacao do BATTFET ativo nos registradores.\n"
                               "  Obs.: VREF e a saida do LDO interno (alimentado por IN ou pela bateria); com so a bateria, VREF ~2,7 V e\n"
                               "  BATTFET liberado, confira VBATT (comando 'a'), o pino DISC, e se SYS esta carregado/em curto.");
}
// ---------------- diagnóstico ----------------
static void dumpMp(int b) {
  if (!muxCanal(b ? CH_BAT2 : CH_BAT1) || !existe(MP_ADDR)) { Serial.printf("\nMP2733 bat%d nao responde\n", b + 1); muxDesliga(); return; }
  uint8_t r[24] = { 0 }; bool ok[24];
  for (int i = 0; i < 24; i++) ok[i] = le(i, r[i]);
  muxDesliga();
  Serial.printf("\n==================== MP2733 bateria %d (MUX canal %d)\n", b + 1, b);
  decodifica(r, ok);
  Serial.println("  Placa: o /CE (pino 18) aparece sem ligacao no esquematico. A carga so acontece com CHG_CONFIG=01 E /CE em 0:\n"
                 "  se CHG_STAT ficar 'nao carregando' com entrada presente, ligue o /CE ao GND.");
}

static void adcOneShot(int b) {
  if (!muxCanal(b ? CH_BAT2 : CH_BAT1)) return;
  uint8_t r8, r3;
  if (le(0x08, r8) && le(0x03, r3)) {
    escreve(0x08, r8 | 0x40);                // EN_ADC_DSG: ADC funciona com so a bateria
    escreve(0x03, (r3 & ~0x40) | 0x80);      // one-shot, ADC_START
    uint8_t v = 0x80; uint32_t t0 = millis();
    while ((v & 0x80) && millis() - t0 < 1000) { delay(10); if (!le(0x03, v)) break; }
    escreve(0x08, r8 & ~0x08);
  }
  muxDesliga();
  dumpMp(b);
}

static void varre() {
  Serial.printf("\n== Varredura I2C (SDA=GPIO%d, SCL=GPIO%d)\n", PINO_SDA, PINO_SCL);
  Wire.end(); pinMode(PINO_SDA, INPUT); pinMode(PINO_SCL, INPUT); delay(2);
  Serial.printf("  linhas em repouso: SDA=%d SCL=%d%s\n", digitalRead(PINO_SDA), digitalRead(PINO_SCL),
                digitalRead(PINO_SDA) && digitalRead(PINO_SCL) ? "" : "  <- em 0: EPS sem 5 V (os pull-ups sao do 5 V da EPS) ou fio errado");
  Wire.begin(PINO_SDA, PINO_SCL, I2C_HZ); Wire.setTimeOut(50);
  auto lista = [](const char *onde) {
    Serial.printf("  %-28s", onde); int n = 0;
    for (uint8_t a = 1; a < 0x78; a++) if (existe(a)) { Serial.printf(" 0x%02X", a); n++; }
    Serial.println(n ? "" : " (nada)");
  };
  bool temMux = existe(MUX_ADDR);
  if (temMux) muxDesliga();
  lista("barramento principal:");
  if (!temMux) { Serial.println("  MUX 0x70 nao respondeu"); return; }
  static const char *esperado[] = { "MP2733 0x4B + MAX17048 0x36", "MP2733 0x4B + MAX17048 0x36", "INA3221 0x40", "INA3221 0x41" };
  for (int c = 0; c < 8; c++) {
    char t[64]; snprintf(t, sizeof t, "canal %d%s:", c, c < 4 ? "" : " (livre)");
    muxCanal(c); lista(t);
    if (c < 4) Serial.printf("  %-28s esperado: %s\n", "", esperado[c]);
  }
  muxDesliga();
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\n\nEPS no ESP32 (porte do eps.c do OBC) - comandos: l s t a f w c");
  Wire.begin(PINO_SDA, PINO_SCL, I2C_HZ);
  Wire.setTimeOut(50);
  varre();
  epsInit(true);
  epsLer();
}

void loop() {
  static uint32_t tKeep = 0, tLer = 0;
  if (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n' || c == ' ') return;
    switch (c) {
      case 'l': dumpMp(0); dumpMp(1); break;
      case 's': varre(); break;
      case 't': epsLer(); break;
      case 'a': adcOneShot(0); adcOneShot(1); break;
      case 'c': periodico = !periodico; Serial.printf("telemetria periodica %s\n", periodico ? "LIGADA" : "desligada"); break;
      case 'f': case 'w':
        for (int b = 0; b < 2; b++) {
          if (!muxCanal(b) || !existe(MP_ADDR)) continue;
          uint8_t v;
          if (c == 'f' && le(0x0A, v)) { escreve(0x0A, v & ~0x20); Serial.printf("bat%d REG0A 0x%02X -> 0x%02X\n", b + 1, v, v & ~0x20); }
          if (c == 'w' && le(0x08, v)) { escreve(0x08, v | 0x08); Serial.printf("bat%d watchdog reiniciado\n", b + 1); }
        }
        muxDesliga(); break;
      default: Serial.printf("comando '%c' desconhecido: l s t a f w c\n", c);
    }
  }
  if (millis() - tKeep >= KEEPALIVE_MS) { tKeep = millis(); epsKeepalive(); }
  if (periodico && millis() - tLer >= LEITURA_MS) { tLer = millis(); epsLer(); }
}
