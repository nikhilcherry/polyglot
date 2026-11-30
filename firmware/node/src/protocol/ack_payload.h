// Payload of the ACK message (type 0x04).
//
// ACK: 8 bytes, big-endian:
//   off len field
//    0   4  acked_sender_id   sender_id of the acknowledged frame (the original sender)
//    4   2  acked_seq         seq of the acknowledged frame
//    6   1  rx_rssi_dbm       int8, RSSI of the acknowledged frame at the ACK sender
//    7   1  rx_snr_qdb        int8, SNR of the acknowledged frame in 0.25 dB steps
// The ACK's own header carries the acknowledging node as sender_id. (sender, seq) names one
// message uniquely within the duplicate-filter window, and a retransmission repeats both, so
// an ACK for any copy confirms the message.
// The frame is 26 bytes. At SF7/CR4/5 that is 8 coded blocks, the same airtime as 24 bytes
// (61.696 ms), so the two quality bytes cost no airtime.
// An ACK is never acknowledged (allowedFlags(Ack) == 0).
#pragma once

#include <stdint.h>

#include "codec.h"

namespace drivelink::protocol {

constexpr uint8_t ACK_PAYLOAD_SIZE = 8;

struct AckPayload {
  uint32_t ackedSenderId = 0;
  uint16_t ackedSeq = 0;
  int8_t rxRssiDbm = 0;
  int8_t rxSnrQuarterDb = 0;
};

// Sets packet.payload / payloadLength. The header is left untouched.
void writeAckPayload(const AckPayload& ack, Packet& packet);

// Returns false unless the packet is an ACK with exactly ACK_PAYLOAD_SIZE payload bytes.
bool readAckPayload(const Packet& packet, AckPayload& out);

}  // namespace drivelink::protocol
