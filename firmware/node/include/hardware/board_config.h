// Board pin map for Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262).
//
// UNVERIFIED: taken from Heltec's V3 pinout and cross-checked against ESPHome and
// RadioLib V3 configs. See docs/hardware-notes.md section 2. Do not reuse these
// values for any other board.
#pragma once

#include <stdint.h>

namespace board {

// SX1262 on a dedicated SPI bus
constexpr int8_t LORA_NSS  = 8;
constexpr int8_t LORA_SCK  = 9;
constexpr int8_t LORA_MOSI = 10;
constexpr int8_t LORA_MISO = 11;
constexpr int8_t LORA_RST  = 12;
constexpr int8_t LORA_BUSY = 13;
constexpr int8_t LORA_DIO1 = 14;

// SX1262 analog front-end wiring. UNVERIFIED: from community Heltec V3 board definitions,
// not Heltec's schematic. Evidence so far is recorded in docs/hardware-notes.md.
constexpr float LORA_TCXO_VOLTAGE = 1.8f;      // TCXO powered from DIO3
constexpr bool LORA_DIO2_AS_RF_SWITCH = true;  // DIO2 drives the antenna T/R switch
constexpr bool LORA_USE_LDO = false;           // false = DC-DC regulator

// OLED (expected SSD1306 at 0x3C) on I2C, powered from Vext
constexpr int8_t OLED_SDA = 17;
constexpr int8_t OLED_SCL = 18;
constexpr int8_t OLED_RST = 21;

// Vext switch: LOW = on
constexpr int8_t VEXT_CTRL = 36;
constexpr int8_t LED       = 35;

// PRG ("BOOT") push button: GPIO0, active LOW, external pull-up on the board. It is also
// the boot strap pin: held down DURING reset, the ESP32-S3 enters download mode instead of
// running the firmware. After boot it is an ordinary input. (The other button, RST, is
// wired to the chip's reset line and cannot be read by software.)
constexpr int8_t PRG_BUTTON = 0;

}  // namespace board
