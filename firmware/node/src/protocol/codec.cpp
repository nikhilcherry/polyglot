#include "codec.h"

#include <string.h>

namespace drivelink::protocol {

namespace {

constexpr size_t OFF_MAGIC = 0;
constexpr size_t OFF_VERSION = 2;
constexpr size_t OFF_TYPE = 3;
constexpr size_t OFF_FLAGS = 4;
constexpr size_t OFF_SENDER = 5;
constexpr size_t OFF_SEQ = 9;
constexpr size_t OFF_TIMESTAMP = 11;
constexpr size_t OFF_PAYLOAD_LEN = 15;
constexpr size_t OFF_PAYLOAD = HEADER_SIZE;
static_assert(OFF_PAYLOAD_LEN + 1 == HEADER_SIZE, "header layout and HEADER_SIZE disagree");

void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}

void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24);
  p[1] = static_cast<uint8_t>(v >> 16);
  p[2] = static_cast<uint8_t>(v >> 8);
  p[3] = static_cast<uint8_t>(v);
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

uint32_t get32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

}  // namespace

bool isKnownMessageType(uint8_t raw) {
  switch (static_cast<MessageType>(raw)) {
    case MessageType::Polyglot:
    case MessageType::Ack:
    case MessageType::Ping:
    case MessageType::Pong:
    case MessageType::Text:
      return true;
  }
  return false;
}

uint8_t allowedFlags(MessageType type) {
  return (type == MessageType::Text || type == MessageType::Polyglot) ? FLAG_ACK_REQUESTED : 0;
}

const char* messageTypeName(MessageType type) {
  switch (type) {
    case MessageType::Polyglot: return "POLYGLOT";
    case MessageType::Ack:  return "ACK";
    case MessageType::Ping: return "PING";
    case MessageType::Pong: return "PONG";
    case MessageType::Text: return "TEXT";
  }
  return "?";
}

const char* decodeResultName(DecodeResult r) {
  switch (r) {
    case DecodeResult::Ok:                 return "OK";
    case DecodeResult::TooShort:           return "TOO_SHORT";
    case DecodeResult::TooLong:            return "TOO_LONG";
    case DecodeResult::BadMagic:           return "BAD_MAGIC";
    case DecodeResult::UnsupportedVersion: return "UNSUPPORTED_VERSION";
    case DecodeResult::PayloadTooLong:     return "PAYLOAD_TOO_LONG";
    case DecodeResult::LengthMismatch:     return "LENGTH_MISMATCH";
    case DecodeResult::BadCrc:             return "BAD_CRC";
    case DecodeResult::UnknownType:        return "UNKNOWN_TYPE";
    case DecodeResult::ReservedFlags:      return "RESERVED_FLAGS";
  }
  return "?";
}

uint16_t crc16(const uint8_t* data, size_t length) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < length; ++i) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                           : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

size_t encode(const Packet& packet, uint8_t* out, size_t capacity) {
  const Header& h = packet.header;
  if (!isKnownMessageType(static_cast<uint8_t>(h.type))) return 0;
  if (h.flags & ~allowedFlags(h.type)) return 0;
  if (packet.payloadLength > MAX_PAYLOAD) return 0;

  const size_t total = PACKET_OVERHEAD + packet.payloadLength;
  if (out == nullptr || capacity < total) return 0;

  out[OFF_MAGIC] = MAGIC_0;
  out[OFF_MAGIC + 1] = MAGIC_1;
  out[OFF_VERSION] = WIRE_VERSION;
  out[OFF_TYPE] = static_cast<uint8_t>(h.type);
  out[OFF_FLAGS] = h.flags;
  put32(out + OFF_SENDER, h.senderId);
  put16(out + OFF_SEQ, h.seq);
  put32(out + OFF_TIMESTAMP, h.timestampMs);
  out[OFF_PAYLOAD_LEN] = packet.payloadLength;
  memcpy(out + OFF_PAYLOAD, packet.payload, packet.payloadLength);

  const size_t crcOffset = HEADER_SIZE + packet.payloadLength;
  put16(out + crcOffset, crc16(out, crcOffset));
  return total;
}

DecodeResult decode(const uint8_t* in, size_t length, Packet& out) {
  // Check order: framing first, then integrity, then meaning. Each check only reads
  // bytes that earlier checks have proven to exist.
  if (in == nullptr || length < PACKET_OVERHEAD) return DecodeResult::TooShort;
  if (length > MAX_PACKET_SIZE) return DecodeResult::TooLong;
  if (in[OFF_MAGIC] != MAGIC_0 || in[OFF_MAGIC + 1] != MAGIC_1) return DecodeResult::BadMagic;
  if (in[OFF_VERSION] != WIRE_VERSION) return DecodeResult::UnsupportedVersion;

  const uint8_t payloadLength = in[OFF_PAYLOAD_LEN];
  if (payloadLength > MAX_PAYLOAD) return DecodeResult::PayloadTooLong;
  if (PACKET_OVERHEAD + payloadLength != length) return DecodeResult::LengthMismatch;

  const size_t crcOffset = HEADER_SIZE + payloadLength;
  if (get16(in + crcOffset) != crc16(in, crcOffset)) return DecodeResult::BadCrc;

  if (!isKnownMessageType(in[OFF_TYPE])) return DecodeResult::UnknownType;
  if (in[OFF_FLAGS] & ~allowedFlags(static_cast<MessageType>(in[OFF_TYPE]))) {
    return DecodeResult::ReservedFlags;
  }

  out.header.type = static_cast<MessageType>(in[OFF_TYPE]);
  out.header.flags = in[OFF_FLAGS];
  out.header.senderId = get32(in + OFF_SENDER);
  out.header.seq = get16(in + OFF_SEQ);
  out.header.timestampMs = get32(in + OFF_TIMESTAMP);
  out.payloadLength = payloadLength;
  memcpy(out.payload, in + OFF_PAYLOAD, payloadLength);
  return DecodeResult::Ok;
}

}  // namespace drivelink::protocol
