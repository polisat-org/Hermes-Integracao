// Stub do Arduino/ESP32 para rodar no PC os sketches REAIS do TT&C (cubesat_ttc.ino e ground_ttc.ino),
// cada um na sua thread, com o E32 simulado por checks/radio_link.cpp.
// Tempo: millis() é o tempo real multiplicado por SIM_ESCALA (o teste roda mais rápido que o real).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>

#define HIGH 1
#define LOW 0
#define INPUT 0
#define OUTPUT 1
#define SERIAL_8N1 0

// Uma placa (ESP32): estado dos pinos e o AUX do E32 (LOW enquanto o módulo transmite).
struct Board {
  const char *nome = "";
  uint8_t pinos[64] = {0};
  uint8_t auxPin = 255;
  std::atomic<uint32_t> auxOcupadoAte{0};   // em millis()
};
extern thread_local Board *g_board;          // placa da thread atual

uint32_t millis();
void delay(uint32_t ms);
void pinMode(uint8_t pin, uint8_t mode);
void digitalWrite(uint8_t pin, uint8_t v);
int digitalRead(uint8_t pin);

class Stream {
 public:
  virtual ~Stream() {}
  virtual int available() = 0;
  virtual int read() = 0;
};

class HardwareSerial : public Stream {
 public:
  explicit HardwareSerial(int n = 0) : n_(n) {}
  void begin(uint32_t baud, uint32_t = 0, int = -1, int = -1) { baud_ = baud; }
  void onReceive(std::function<void()> cb) { std::lock_guard<std::mutex> l(cbM_); cb_ = cb; }
  int available() override { std::lock_guard<std::mutex> l(m_); return (int)rx_.size(); }
  int read() override {
    std::lock_guard<std::mutex> l(m_);
    if (rx_.empty()) return -1;
    int v = rx_.front(); rx_.pop_front(); return v;
  }
  size_t write(uint8_t b) { return write(&b, 1); }
  size_t write(const uint8_t *d, size_t n) { if (aoEscrever) aoEscrever(d, n); return n; }
  void flush() {}
  // ---- lado do simulador
  std::function<void(const uint8_t *, size_t)> aoEscrever;   // para onde vão os bytes transmitidos
  void injeta(const uint8_t *d, size_t n) {                  // bytes "chegando" no pino RX
    { std::lock_guard<std::mutex> l(m_); for (size_t i = 0; i < n; i++) rx_.push_back(d[i]); }
    std::lock_guard<std::mutex> l(cbM_);
    if (cb_) cb_();
  }
  uint32_t baud() const { return baud_; }

 private:
  int n_;
  uint32_t baud_ = 0;
  std::mutex m_, cbM_;
  std::deque<uint8_t> rx_;
  std::function<void()> cb_;
};
