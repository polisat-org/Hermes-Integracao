/*
 * Lado OBC do teste cruzado: usa os arquivos REAIS do OBC (stateMachineInVSCode/Core),
 * sem HAL, para montar os quadros que o OBC manda ao TT&C e para interpretar os bytes do ADCS.
 * Compilado em C (os tipos do OBC colidem de nome com os do TT&C, por isso ficam isolados aqui).
 */
#include <string.h>
#include <math.h>

#include "customTypes.h"
#include "hermes_protocol.h"
#include "payload_downlink.h"
#include "adcs_link.h"

size_t obc_frame_size_payload_rx(void) { return HERMES_FRAME_SIZE; }
size_t obc_sizeof_telemetry(void) { return sizeof(Telemetry_t); }

/* Bloco do Pi (4080 + 32 B) -> quadros 'P' e 'H', como a task Mission faz depois do DMA. */
int obc_payload_to_frames(const uint8_t *bloco, size_t len,
                          uint8_t *quadroP, size_t *lenP,
                          uint8_t *quadroH, size_t *lenH,
                          unsigned *validos, unsigned *vazios, unsigned *descartados,
                          int *tcs_ok, int16_t *tcs_min_x100)
{
    static Plane_t planes[HERMES_NUM_PLANES];
    static PlaneDown_t down[PLD_DOWN_MAX_PLANES];
    if (len != HERMES_FRAME_SIZE) return 0;
    memcpy(planes, bloco, HERMES_BUFFER_SIZE);               /* = HermesAdsb_Take() */
    PldCompactStats_t st;
    size_t n = pld_compact(planes, down, &st);
    *validos = st.validos; *vazios = st.vazios; *descartados = st.descartados;
    static PldMsgs_t msgs; pld_msgs_reset(&msgs);
    PldDownHeader_t hdr = { .seq = 7, .tx_met_ms = st.met_max_s >= 0.0f ? (uint32_t)(st.met_max_s * 1000.0f) + 120U : 0U,
                            .mensagens = pld_msgs_update(&msgs, planes) };   /* = missionTask do OBC */
    *lenP = pld_build_frame(down, n, &hdr, quadroP, PLD_DOWN_FRAME_MAX);
    PldTcs_t tcs;
    *tcs_ok = pld_tcs_decode(&bloco[HERMES_BUFFER_SIZE], &tcs);
    *tcs_min_x100 = *tcs_ok ? pld_tcs_minima(&tcs) : PLD_TCS_TEMP_INVALIDA;
    *lenH = pld_build_tcs_frame(&bloco[HERMES_BUFFER_SIZE], quadroH, PLD_TCS_FRAME_SIZE);
    return 1;
}

/* Quadro 'T' com um valor distinto em cada campo (pega troca de ordem/tipo de campo). */
size_t obc_build_T(uint8_t *out)
{
    Telemetry_t t;
    memset(&t, 0, sizeof t);
    t.hora = 1; t.minuto = 2; t.segundo = 3; t.dia = 4; t.mes = 5; t.ano = 6;
    t.temperatura_bateria = 7.5f; t.temperatura_estrutura = 8.5f; t.umidade = 9.5f; t.pressao = 10.5f;
    t.deploy_antena = 1;   /* o OBC só escreve 0 ou 1 */
    t.tensao_13v8 = 12.5f; t.tensao_5v = 13.5f; t.corrente_13v8 = 14.5f; t.corrente_5v = 15.5f;
    t.tensao_painel_solar_1 = 16.5f; t.tensao_painel_solar_2 = 17.5f;
    t.tensao_painel_solar_3 = 18.5f; t.tensao_painel_solar_4 = 19.5f;
    t.status_carregador_1 = 20; t.status_carregador_2 = 21; t.falha_carregador_1 = 22; t.falha_carregador_2 = 23;
    t.adc_tensao_sistema_1 = 24; t.adc_tensao_sistema_2 = 25; t.adc_tensao_ntc_1 = 26; t.adc_tensao_ntc_2 = 27;
    t.adc_corrente_carga_1 = 28; t.adc_corrente_carga_2 = 29; t.adc_corrente_sistema_1 = 30; t.adc_corrente_sistema_2 = 31;
    memcpy(t.angulo_apontamento, "270.5", 6);
    t.tensao_bateria_1 = 3201; t.tensao_bateria_2 = 3202; t.carga_bateria_1 = 3303; t.carga_bateria_2 = 3304;
    t.taxa_carga_descarga_bateria_1 = -35; t.taxa_carga_descarga_bateria_2 = 36;
    t.modo = 3; t.estado = 5; t.ultimo_tc = 0x09; t.resultado_tc = 2; t.seq_t = 201;
    out[0] = 'T';                                           /* = StartTransmitTask */
    memcpy(&out[1], &t, sizeof t);
    return 1 + sizeof t;
}

/* Quadro 'Z' (StartDetumblingTask). */
size_t obc_build_Z(const char az[6], uint8_t *out)
{
    out[0] = 'Z';
    memcpy(&out[1], az, ADCS_AZ_LEN);
    return 1 + ADCS_AZ_LEN;
}

/* Parser do ADCS (ISR do OBC). Devolve 0 nada, 1 azimute, 2 estado. */
static AdcsAzParser g_parser;
void obc_adcs_reset(void) { adcs_az_init(&g_parser); }
int obc_adcs_feed(uint8_t b, char az[6], uint8_t est[3])
{
    AdcsEstado e;
    AdcsMsgTipo t = adcs_feed(&g_parser, b, az, &e);
    if (t == ADCS_MSG_ESTADO) { est[0] = e.detumbling; est[1] = e.busca; est[2] = e.falha; }
    return (int)t;
}
uint8_t obc_adcs_cmd(int i)
{
    const uint8_t c[] = { ADCS_CMD_DETUMBLING_INICIA, ADCS_CMD_DETUMBLING_PARA,
                          ADCS_CMD_AZIMUTE_INICIA, ADCS_CMD_AZIMUTE_PARA, ADCS_CMD_REINICIA };
    return c[i];
}
unsigned obc_adcs_baud(void) { return ADCS_BAUD; }
