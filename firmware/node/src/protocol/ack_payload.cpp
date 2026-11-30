#include "ack_payload.h"

namespace drivelink::protocol {

void writeAckPayload(const AckPayload& ack, Packet& packet) {
  uint8_t* p = packet.payload;
  p[0] = static_cast<uint8_t>(ack.ackedSenderId >> 24);
  p[1] = static_cast<uint8_t>(ack.ackedSenderId >> 16);
  p[2] = static_cast<uint8_t>(ack.ackedSenderId >> 8);
  p[3] = static_cast<uint8_t>(ack.ackedSenderId);
  p[4] = static_cast<uint8_t>(ack.ackedSeq >> 8);
  p[5] = static_cast<uint8_t>(ack.ackedSeq);
  p[6] = static_cast<uint8_t>(ack.rxRssiDbm);
  p[7] = static_cast<uint8_t>(ack.rxSnrQuarterDb);
  packet.payloadLength = ACK_PAYLOAD_SIZE;
}

bool readAckPayload(const Packet& packet, AckPayload& out) {
  if (packet.header.type != MessageType::Ack) return false;
  if (packet.payloadLength != ACK_PAYLOAD_SIZE) return false;
  const uint8_t* p = packet.payload;
  out.ackedSenderId = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                      (static_cast<uint32_t>(p[2]) << 8) | p[3];
  out.ackedSeq = static_cast<uint16_t>((p[4] << 8) | p[5]);
  out.rxRssiDbm = static_cast<int8_t>(p[6]);
  out.rxSnrQuarterDb = static_cast<int8_t>(p[7]);
  return true;
}

}  // namespace drivelink::protocol
