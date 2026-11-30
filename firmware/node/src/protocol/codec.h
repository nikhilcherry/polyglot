// DriveLink v0.2 packet format and binary codec. Pure C++: no Arduino, no radio.
//
// Wire format (all multi-byte fields big-endian), see docs/protocol-v0.2.md:
//   off len field
//    0   2  magic        0x44 0x4C ("DL")
//    2   1  version      0x02
//    3   1  type         MessageType
//    4   1  flags        bit 0 = ACK_REQUESTED; all other bits reserved (must be 0)
//    5   4  sender_id    node ID
//    9   2  seq          per-sender sequence number, wraps
//   11   4  timestamp    sender uptime in ms (monotonic per boot, wraps after ~49.7 days)
//   15   1  payload_len  0..MAX_PAYLOAD
//   16   n  payload
//  16+n  2  crc16        CRC-16/CCITT-FALSE over bytes 0..15+n
// The CRC detects accidental corruption only. It does NOT authenticate the sender (Phase 3).
//
// v0.2 vs v0.1: adds the ACK type (0x04) and the ACK_REQUESTED flag. A retransmission is
// byte-identical to the original (same seq and timestamp), so receivers recognise it as a
// duplicate of the same message.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "message_types.h"

namespace drivelink::protocol {

constexpr uint8_t MAGIC_0 = 0x44;
constexpr uint8_t MAGIC_1 = 0x4C;
constexpr uint8_t WIRE_VERSION = 0x02;

constexpr size_t HEADER_SIZE = 16;
constexpr size_t CRC_SIZE = 2;
constexpr size_t PACKET_OVERHEAD = HEADER_SIZE + CRC_SIZE;
constexpr size_t MAX_PAYLOAD = 46;
constexpr size_t MAX_PACKET_SIZE = PACKET_OVERHEAD + MAX_PAYLOAD;  // 64 bytes

// Header flags.
// ACK_REQUESTED: the receiver must answer with an ACK naming (sender_id, seq), and must
// answer again if the same frame arrives again (the first ACK may have been lost).
constexpr uint8_t FLAG_ACK_REQUESTED = 0x01;

// Flags a given message type may carry. Anything else is rejected (ReservedFlags):
// only TEXT and a valid Polyglot FIRE may request an ACK, and an ACK is never itself acknowledged.
uint8_t allowedFlags(MessageType type);

struct Header {
  MessageType type = MessageType::Ping;
  uint8_t flags = 0;
  uint32_t senderId = 0;
  uint16_t seq = 0;
  uint32_t timestampMs = 0;
};

struct Packet {
  Header header;
  uint8_t payloadLength = 0;
  uint8_t payload[MAX_PAYLOAD] = {};

  bool ackRequested() const { return (header.flags & FLAG_ACK_REQUESTED) != 0; }
};

enum class DecodeResult : uint8_t {
  Ok,
  TooShort,            // fewer bytes than the fixed overhead
  TooLong,             // more than MAX_PACKET_SIZE
  BadMagic,            // not a DriveLink packet
  UnsupportedVersion,
  PayloadTooLong,      // payload_len field > MAX_PAYLOAD
  LengthMismatch,      // payload_len disagrees with the frame size (truncated or padded)
  BadCrc,
  UnknownType,
  ReservedFlags,       // a flag bit that is undefined, or not allowed for this type, is set
};

const char* decodeResultName(DecodeResult r);

// Writes the packet into `out`. Returns the number of bytes written, or 0 if the packet is
// invalid (unknown type, disallowed flags, payload too long) or `capacity` is too small.
size_t encode(const Packet& packet, uint8_t* out, size_t capacity);

// Validates and parses `length` bytes. Never reads outside [in, in + length).
// `out` is only meaningful when the result is Ok.
DecodeResult decode(const uint8_t* in, size_t length, Packet& out);

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR.
uint16_t crc16(const uint8_t* data, size_t length);

}  // namespace drivelink::protocol
