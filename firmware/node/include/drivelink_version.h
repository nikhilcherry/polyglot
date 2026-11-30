// DriveLink version identifiers.
#pragma once

#include <stdint.h>

namespace drivelink {

constexpr const char* DRIVELINK_VERSION = "0.2";
// On-air protocol version byte (header field), independent of firmware stage.
constexpr uint8_t PROTOCOL_VERSION = 0x02;
// Development checkpoint, shown in the serial banner.
constexpr const char* FIRMWARE_STAGE = "P1.6 reliable MAC (CAD + ACK)";

}  // namespace drivelink
