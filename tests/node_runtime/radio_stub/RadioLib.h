// Host double for compiling the real LoRa adapter and driving its channel-check entry point.
#pragma once
#include <cstddef>
#include <cstdint>
#include "SPI.h"

using RadioLibIrqFlags_t = uint32_t;
enum { RADIOLIB_IRQ_RX_DONE, RADIOLIB_IRQ_CRC_ERR, RADIOLIB_IRQ_HEADER_ERR,
       RADIOLIB_IRQ_PREAMBLE_DETECTED, RADIOLIB_IRQ_CAD_DONE, RADIOLIB_IRQ_TIMEOUT };
enum { RADIOLIB_SX126X_IRQ_RX_DONE = 1, RADIOLIB_SX126X_IRQ_HEADER_VALID = 2,
       RADIOLIB_SX126X_IRQ_PREAMBLE_DETECTED = 4, RADIOLIB_SX126X_IRQ_CAD_DETECTED = 8,
       RADIOLIB_SX126X_IRQ_CAD_DONE = 16, RADIOLIB_SX126X_IRQ_TIMEOUT = 32,
       RADIOLIB_SX126X_IRQ_TX_DONE = 64, RADIOLIB_SX126X_IRQ_HEADER_ERR = 128,
       RADIOLIB_SX126X_IRQ_CRC_ERR = 256 };
enum { RADIOLIB_SX126X_CAD_ON_1_SYMB, RADIOLIB_SX126X_CAD_ON_2_SYMB,
       RADIOLIB_SX126X_CAD_ON_4_SYMB, RADIOLIB_SX126X_CAD_ON_8_SYMB,
       RADIOLIB_SX126X_CAD_ON_16_SYMB };
constexpr int RADIOLIB_IRQ_CAD_DEFAULT_FLAGS = 0, RADIOLIB_IRQ_RX_DEFAULT_FLAGS = 0,
    RADIOLIB_SX126X_CAD_GOTO_RX = 1, RADIOLIB_SX126X_RX_TIMEOUT_INF = 0,
    RADIOLIB_RADIO_MODE_TX = 1, RADIOLIB_ERR_NONE = 0, RADIOLIB_ERR_CRC_MISMATCH = -1;
struct ChannelScanConfig_t {
  struct { uint32_t symNum, detPeak, detMin, exitMode, timeout, irqFlags, irqMask; } cad;
};
struct RadioModeConfig_t {
  struct { const uint8_t* data; size_t len; int addr; } transmit;
};
struct Module { Module(int, int, int, int, TestSpi&) {} };
struct SX1262 {
  SX1262(Module*) {}
  static inline uint32_t irq = 0;
  static inline unsigned scans = 0;
  void (*interrupt)() = nullptr;
  int begin(float, float, int, int, int, int, int, float, bool) { return 0; }
  int setDio2AsRfSwitch(bool) { return 0; }
  int setCRC(int) { return 0; }
  int setStandbyXOSC(bool) { return 0; }
  void setPacketReceivedAction(void (*fn)()) { interrupt = fn; }
  int calculateRxTimeout(int us) { return us; }
  int startReceive(int timeout, uint32_t, uint32_t) {
    irq = timeout ? RADIOLIB_SX126X_IRQ_TIMEOUT : 0;
    if (timeout) interrupt();
    return 0;
  }
  uint32_t getIrqFlags() { return irq; }
  void finishReceive() { irq = 0; }
  void clearIrqFlags(uint32_t flags) { irq &= ~flags; }
  int startChannelScan(ChannelScanConfig_t&) { ++scans; return 0; }
  int standby() { return 0; }
  int setOutputPower(int) { return 0; }
  int stageMode(int, RadioModeConfig_t*) { return 0; }
  int launchMode() { return 0; }
  void finishTransmit() {}
  size_t getPacketLength() { return 0; }
  int readData(uint8_t*, size_t) { return 0; }
  float getRSSI(bool = true) { return 0; }
  float getSNR() { return 0; }
  int getTimeOnAir(size_t) { return 0; }
};
