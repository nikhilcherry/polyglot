#include "diag_payload.h"

#include <math.h>

namespace drivelink::protocol {

namespace {

int8_t saturateToInt8(float v) {
  if (!(v == v)) return 0;  // NaN
  const float r = roundf(v);
  if (r > 127.0f) return 127;
  if (r < -128.0f) return -128;
  return static_cast<int8_t>(r);
}

}  // namespace

int8_t rssiToWire(float rssiDbm) { return saturateToInt8(rssiDbm); }
int8_t snrToWire(float snrDb) { return saturateToInt8(snrDb * 4.0f); }
float snrFromWire(int8_t quarterDb) { return static_cast<float>(quarterDb) / 4.0f; }

void writePongPayload(const PongPayload& pong, Packet& packet) {
  uint8_t* p = packet.payload;
  p[0] = static_cast<uint8_t>(pong.pingSenderId >> 24);
  p[1] = static_cast<uint8_t>(pong.pingSenderId >> 16);
  p[2] = static_cast<uint8_t>(pong.pingSenderId >> 8);
  p[3] = static_cast<uint8_t>(pong.pingSenderId);
  p[4] = static_cast<uint8_t>(pong.pingSeq >> 8);
  p[5] = static_cast<uint8_t>(pong.pingSeq);
  p[6] = static_cast<uint8_t>(pong.pingTimestampMs >> 24);
  p[7] = static_cast<uint8_t>(pong.pingTimestampMs >> 16);
  p[8] = static_cast<uint8_t>(pong.pingTimestampMs >> 8);
  p[9] = static_cast<uint8_t>(pong.pingTimestampMs);
  p[10] = static_cast<uint8_t>(pong.pingRssiDbm);
  p[11] = static_cast<uint8_t>(pong.pingSnrQuarterDb);
  packet.payloadLength = PONG_PAYLOAD_SIZE;
}

bool readPongPayload(const Packet& packet, PongPayload& out) {
  if (packet.header.type != MessageType::Pong) return false;
  if (packet.payloadLength != PONG_PAYLOAD_SIZE) return false;
  const uint8_t* p = packet.payload;
  out.pingSenderId = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                     (static_cast<uint32_t>(p[2]) << 8) | p[3];
  out.pingSeq = static_cast<uint16_t>((p[4] << 8) | p[5]);
  out.pingTimestampMs = (static_cast<uint32_t>(p[6]) << 24) | (static_cast<uint32_t>(p[7]) << 16) |
                        (static_cast<uint32_t>(p[8]) << 8) | p[9];
  out.pingRssiDbm = static_cast<int8_t>(p[10]);
  out.pingSnrQuarterDb = static_cast<int8_t>(p[11]);
  return true;
}

bool isValidPing(const Packet& packet) {
  return packet.header.type == MessageType::Ping && packet.payloadLength == PING_PAYLOAD_SIZE;
}

}  // namespace drivelink::protocol
