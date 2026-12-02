// Board-level hardware: power rails, status LED and chip identity.
// Knows nothing about radios, protocols or the display contents.
#pragma once

#include <stdint.h>

namespace drivelink::hal {

struct Identity {
  uint8_t mac[6];
  uint32_t nodeId;  // low 4 bytes of the base MAC (provisional, D-005)
  char role;        // 'A', 'B' or node_roles::UNASSIGNED
};

// Configures the LED, switches on Vext and optionally resets the OLED.
void init(bool resetOled = true);

Identity readIdentity();

void setLed(bool on);

}  // namespace drivelink::hal
