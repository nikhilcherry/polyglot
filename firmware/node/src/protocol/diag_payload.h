// Payloads of the diagnostic messages.
//
// PING: empty payload. The header (sender, seq, timestamp) carries everything needed.
// PONG: 12 bytes, big-endian:
//   off len field
//    0   4  ping_sender_id    whom this answers (the original pinger)
//    4   2  ping_seq          seq of the answered PING
//    6   4  ping_timestamp    timestamp of the answered PING, echoed unchanged, so the
//                             pinger computes RTT against its own clock
//   10   1  ping_rssi_dbm     int8, RSSI of the PING as measured by the responder
//   11   1  ping_snr_qdb      int8, SNR of the PING in 0.25 dB steps
// Echoing the responder's measurement lets each node see link quality in BOTH directions.
#pragma once

#include <stdint.h>

#include "codec.h"

namespace drivelink::protocol {

constexpr uint8_t PING_PAYLOAD_SIZE = 0;
constexpr uint8_t PONG_PAYLOAD_SIZE = 12;

struct PongPayload {
  uint32_t pingSenderId = 0;
  uint16_t pingSeq = 0;
  uint32_t pingTimestampMs = 0;
  int8_t pingRssiDbm = 0;
  int8_t pingSnrQuarterDb = 0;
};

// Out-of-range measurements saturate to the int8 limits.
int8_t rssiToWire(float rssiDbm);
int8_t snrToWire(float snrDb);
float snrFromWire(int8_t quarterDb);

// Sets packet.payload / payloadLength. The header is left untouched.
void writePongPayload(const PongPayload& pong, Packet& packet);

// Returns false unless the packet is a PONG with exactly PONG_PAYLOAD_SIZE payload bytes.
bool readPongPayload(const Packet& packet, PongPayload& out);

// Returns true if the packet is a PING with a well-formed (empty) payload.
bool isValidPing(const Packet& packet);

}  // namespace drivelink::protocol
