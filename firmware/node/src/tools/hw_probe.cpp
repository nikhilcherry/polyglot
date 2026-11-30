// DriveLink Phase 0 hardware probe.
//
// Identifies the MCU, the OLED and the LoRa radio, and reports the results on
// serial and on the OLED. This firmware NEVER transmits RF: the radio is reset,
// one register is read over SPI, and then the radio is put to sleep.
// Build with: pio run -e hw_probe -t upload  (use it to qualify any new board).

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <U8g2lib.h>

#include "hardware/board_config.h"

#if !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "Probe is written for the ESP32-S3 (Heltec V3). See docs/hardware-notes.md."
#endif

namespace {

constexpr uint8_t OLED_ADDR = 0x3C;

// SX126x SPI commands and the register holding its ASCII version string.
constexpr uint8_t SX126X_CMD_READ_REGISTER = 0x1D;
constexpr uint8_t SX126X_CMD_SET_SLEEP = 0x84;
constexpr uint16_t SX126X_REG_VERSION_STRING = 0x0320;
constexpr size_t SX126X_VERSION_LEN = 16;

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, board::OLED_SCL,
                                         board::OLED_SDA);

struct ProbeResult {
  uint8_t mac[6];
  uint32_t nodeIdCandidate;
  bool oledAck;
  bool radioBusyReleased;
  bool radioIsSx126x;
  char radioVersion[SX126X_VERSION_LEN + 1];
};

ProbeResult result;

void readMac(uint8_t out[6]) {
  const uint64_t efuse = ESP.getEfuseMac();
  for (int i = 0; i < 6; ++i) {
    out[i] = static_cast<uint8_t>(efuse >> (8 * i));
  }
}

bool waitBusyLow(uint32_t timeoutMs) {
  const uint32_t start = millis();
  while (digitalRead(board::LORA_BUSY) == HIGH) {
    if (millis() - start > timeoutMs) return false;
    delay(1);
  }
  return true;
}

// Resets the radio and reads the SX126x version string. Returns false if BUSY
// never releases, which suggests no SX126x on these pins.
bool probeSx126x(char* version) {
  pinMode(board::LORA_NSS, OUTPUT);
  digitalWrite(board::LORA_NSS, HIGH);
  pinMode(board::LORA_BUSY, INPUT);
  pinMode(board::LORA_RST, OUTPUT);

  digitalWrite(board::LORA_RST, LOW);
  delay(2);
  digitalWrite(board::LORA_RST, HIGH);
  if (!waitBusyLow(100)) return false;

  SPI.begin(board::LORA_SCK, board::LORA_MISO, board::LORA_MOSI, -1);
  SPI.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));

  digitalWrite(board::LORA_NSS, LOW);
  SPI.transfer(SX126X_CMD_READ_REGISTER);
  SPI.transfer(static_cast<uint8_t>(SX126X_REG_VERSION_STRING >> 8));
  SPI.transfer(static_cast<uint8_t>(SX126X_REG_VERSION_STRING & 0xFF));
  SPI.transfer(0x00);  // status byte returned during the NOP
  for (size_t i = 0; i < SX126X_VERSION_LEN; ++i) {
    const uint8_t c = SPI.transfer(0x00);
    version[i] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
  }
  version[SX126X_VERSION_LEN] = '\0';
  digitalWrite(board::LORA_NSS, HIGH);

  // Cold-start sleep: lowest power, and guarantees the radio stays idle.
  if (waitBusyLow(100)) {
    digitalWrite(board::LORA_NSS, LOW);
    SPI.transfer(SX126X_CMD_SET_SLEEP);
    SPI.transfer(0x00);
    digitalWrite(board::LORA_NSS, HIGH);
  }

  SPI.endTransaction();
  return true;
}

void powerOled() {
  pinMode(board::VEXT_CTRL, OUTPUT);
  digitalWrite(board::VEXT_CTRL, LOW);
  delay(50);
  pinMode(board::OLED_RST, OUTPUT);
  digitalWrite(board::OLED_RST, LOW);
  delay(20);
  digitalWrite(board::OLED_RST, HIGH);
  delay(20);
}

void scanI2c() {
  Serial.print("I2C devices:");
  int found = 0;
  for (uint8_t addr = 1; addr < 127; ++addr) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf(" 0x%02X", addr);
      ++found;
    }
  }
  Serial.println(found ? "" : " none");
}

void printReport() {
  Serial.println();
  Serial.println("=== DriveLink Phase 0 hardware probe (NO RF TX) ===");
  Serial.printf("Chip model    : %s rev %d, %d cores @ %lu MHz\n", ESP.getChipModel(),
                ESP.getChipRevision(), ESP.getChipCores(),
                static_cast<unsigned long>(ESP.getCpuFreqMHz()));
  Serial.printf("Flash size    : %lu bytes\n", static_cast<unsigned long>(ESP.getFlashChipSize()));
  Serial.printf("PSRAM size    : %lu bytes\n", static_cast<unsigned long>(ESP.getPsramSize()));
  Serial.printf("Base MAC      : %02X:%02X:%02X:%02X:%02X:%02X\n", result.mac[0], result.mac[1],
                result.mac[2], result.mac[3], result.mac[4], result.mac[5]);
  Serial.printf("Node ID cand. : %08lX\n", static_cast<unsigned long>(result.nodeIdCandidate));
  Serial.printf("OLED @0x%02X   : %s\n", OLED_ADDR, result.oledAck ? "ACK" : "NO ACK");
  if (!result.radioBusyReleased) {
    Serial.println("Radio         : BUSY stuck high - no SX126x on documented pins");
  } else {
    Serial.printf("Radio version : \"%s\" -> %s\n", result.radioVersion,
                  result.radioIsSx126x ? "SX126x family" : "NOT an SX126x response");
  }
}

void drawReport() {
  if (!result.oledAck) return;
  char line[24];
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawStr(0, 10, "DRIVELINK P0 PROBE");
  snprintf(line, sizeof(line), "NODE: %08lX", static_cast<unsigned long>(result.nodeIdCandidate));
  oled.drawStr(0, 22, line);
  oled.drawStr(0, 34, ESP.getChipModel());
  oled.drawStr(0, 46, result.radioIsSx126x ? "RADIO: SX126x" : "RADIO: UNKNOWN");
  oled.drawStr(0, 58, "RF TX: DISABLED");
  oled.sendBuffer();
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(1500);  // give the serial monitor time to attach

  pinMode(board::LED, OUTPUT);

  readMac(result.mac);
  result.nodeIdCandidate = (static_cast<uint32_t>(result.mac[2]) << 24) |
                           (static_cast<uint32_t>(result.mac[3]) << 16) |
                           (static_cast<uint32_t>(result.mac[4]) << 8) | result.mac[5];

  // U8g2 starts the Wire bus on the OLED pins itself; it hangs if Wire was
  // already started, so it must initialise before the I2C scan.
  powerOled();
  Serial.println("[probe] OLED init");
  Serial.flush();
  oled.begin();
  scanI2c();
  Wire.beginTransmission(OLED_ADDR);
  result.oledAck = (Wire.endTransmission() == 0);

  Serial.println("[probe] radio");
  Serial.flush();
  result.radioBusyReleased = probeSx126x(result.radioVersion);
  result.radioIsSx126x =
      result.radioBusyReleased && strstr(result.radioVersion, "SX126") != nullptr;

  printReport();
  drawReport();
}

void loop() {
  // Heartbeat so a running board is visible; repeat the report for late monitors.
  static uint32_t lastReport = 0;
  digitalWrite(board::LED, (millis() / 500) % 2);
  if (millis() - lastReport > 10000) {
    lastReport = millis();
    printReport();
  }
  delay(10);
}
