// Stub do SoftwareSerial: grava o que o ADCS transmite num buffer global
// (lido pelo teste ADCS -> OBC) e devolve bytes injetados como "recebidos".
#pragma once
#include <stdint.h>
#include <stddef.h>

extern uint8_t g_adcs_tx[4096];
extern size_t g_adcs_tx_len;

class SoftwareSerial {
 public:
  SoftwareSerial(uint8_t, uint8_t) {}
  void begin(uint32_t) {}
  int available() { return 0; }
  int read() { return -1; }
  size_t write(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n && g_adcs_tx_len < sizeof(g_adcs_tx); i++) g_adcs_tx[g_adcs_tx_len++] = b[i];
    return n;
  }
};
