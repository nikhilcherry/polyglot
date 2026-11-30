// DriveLink message type codes (1 byte on air).
//
// Ranges are reserved now, so later phases don't need renumbering:
//   0x01-0x0F  discovery / link   (HELLO 0x01, HELLO_ACK 0x02, HEARTBEAT 0x03: Phase 2;
//                                  ACK 0x04: implemented)
//   0x10-0x2F  application        (TELEMETRY, INTENT, ALERT: Phase 4+)
//   0x70-0x7F  diagnostics
// Only implemented types are accepted by the codec. Anything else is rejected as unknown.
#pragma once

#include <stdint.h>

namespace drivelink::protocol {

enum class MessageType : uint8_t {
  Ack = 0x04,   // link: confirms one frame that carried FLAG_ACK_REQUESTED (see ack_payload.h)
  Polyglot = 0x10,  // versioned FIRE / RESULT for enrolled peers
  Ping = 0x70,  // diagnostic: "I am here"; the receiver answers with Pong
  Pong = 0x71,  // diagnostic: echoes a Ping, plus how well it was received
  Text = 0x72,  // diagnostic/test: free text (UTF-8 bytes, not NUL-terminated)
};

bool isKnownMessageType(uint8_t raw);
const char* messageTypeName(MessageType type);

}  // namespace drivelink::protocol
