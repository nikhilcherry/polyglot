#include "board.h"

#include <Arduino.h>

#include "config/node_roles.h"
#include "hardware/board_config.h"

namespace drivelink::hal {

void init(bool resetOled) {
  pinMode(board::LED, OUTPUT);
  digitalWrite(board::LED, LOW);

  // Vext powers the OLED; LOW = on. Give the rail time to settle.
  pinMode(board::VEXT_CTRL, OUTPUT);
  digitalWrite(board::VEXT_CTRL, LOW);
  delay(50);

  if (!resetOled) return;
  pinMode(board::OLED_RST, OUTPUT);
  digitalWrite(board::OLED_RST, LOW);
  delay(20);
  digitalWrite(board::OLED_RST, HIGH);
  delay(20);
}

Identity readIdentity() {
  Identity id{};
  const uint64_t efuse = ESP.getEfuseMac();
  for (int i = 0; i < 6; ++i) {
    id.mac[i] = static_cast<uint8_t>(efuse >> (8 * i));
  }
  id.nodeId = (static_cast<uint32_t>(id.mac[2]) << 24) | (static_cast<uint32_t>(id.mac[3]) << 16) |
              (static_cast<uint32_t>(id.mac[4]) << 8) | id.mac[5];
  id.role = node_roles::roleFor(id.nodeId);
  return id;
}

void setLed(bool on) { digitalWrite(board::LED, on ? HIGH : LOW); }

}  // namespace drivelink::hal
