// Compila UM sketch real do TT&C dentro de um namespace, para os dois (satélite e solo) caberem
// no mesmo executável. Uso: g++ -DSKETCH='"<caminho do .ino>"' -DNS=sat|gnd ...
#include <Arduino.h>
#include <esp_system.h>
#include <atomic>
#include <thread>

namespace NS {
HardwareSerial Serial(0);   // USB do ESP32 (só o ground_ttc usa)
#include SKETCH

HardwareSerial &usb() { return Serial; }
HardwareSerial &radio() { return LoraSerial; }
#ifdef SAT
HardwareSerial &obc() { return ObcSerial; }
#endif
void roda(Board *b, std::atomic<bool> &parar) {
  g_board = b;
  setup();
  while (!parar) { loop(); std::this_thread::yield(); }
}
}  // namespace NS
