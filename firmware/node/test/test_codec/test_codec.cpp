// Host unit tests for the DriveLink v0.2 codec, diagnostic payloads and the ACK payload.
#include <math.h>
#include <string.h>
#include <unity.h>

#include "protocol/ack_payload.h"
#include "protocol/codec.h"
#include "protocol/diag_payload.h"

using namespace drivelink::protocol;

namespace {

Packet makePing() {
  Packet p;
  p.header.type = MessageType::Ping;
  p.header.senderId = 0xC1E2B70C;
  p.header.seq = 0x1234;
  p.header.timestampMs = 0x00ABCDEF;
  return p;
}

// Re-seals a hand-modified frame so that a check *after* the CRC can be exercised.
void reseal(uint8_t* frame, size_t length) {
  const uint16_t crc = crc16(frame, length - CRC_SIZE);
  frame[length - 2] = static_cast<uint8_t>(crc >> 8);
  frame[length - 1] = static_cast<uint8_t>(crc);
}

size_t encodedPing(uint8_t* buf) { return encode(makePing(), buf, MAX_PACKET_SIZE); }

}  // namespace

void setUp() {}
void tearDown() {}

void test_crc16_standard_check_value() {
  const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  TEST_ASSERT_EQUAL_HEX16(0x29B1, crc16(check, sizeof(check)));
}

void test_ping_wire_layout_is_exact_and_big_endian() {
  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encodedPing(buf);
  const uint8_t expectedHeader[HEADER_SIZE] = {
      0x44, 0x4C,              // magic "DL"
      0x02,                    // version
      0x70,                    // PING
      0x00,                    // flags
      0xC1, 0xE2, 0xB7, 0x0C,  // sender
      0x12, 0x34,              // seq
      0x00, 0xAB, 0xCD, 0xEF,  // timestamp
      0x00,                    // payload_len
  };
  TEST_ASSERT_EQUAL_UINT32(PACKET_OVERHEAD, n);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expectedHeader, buf, HEADER_SIZE);
  const uint16_t crc = crc16(buf, HEADER_SIZE);
  TEST_ASSERT_EQUAL_HEX8(crc >> 8, buf[16]);
  TEST_ASSERT_EQUAL_HEX8(crc & 0xFF, buf[17]);
}

void test_round_trip_ping() {
  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encodedPing(buf);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  TEST_ASSERT_EQUAL(MessageType::Ping, out.header.type);
  TEST_ASSERT_EQUAL_HEX32(0xC1E2B70C, out.header.senderId);
  TEST_ASSERT_EQUAL_HEX16(0x1234, out.header.seq);
  TEST_ASSERT_EQUAL_HEX32(0x00ABCDEF, out.header.timestampMs);
  TEST_ASSERT_TRUE(isValidPing(out));
}

void test_round_trip_pong_payload() {
  Packet p;
  p.header.type = MessageType::Pong;
  p.header.senderId = 0xC1E2B358;
  p.header.seq = 0xFFFF;
  p.header.timestampMs = 0xFFFFFFFF;
  PongPayload pong;
  pong.pingSenderId = 0xC1E2B70C;
  pong.pingSeq = 0x0102;
  pong.pingTimestampMs = 0xDEADBEEF;
  pong.pingRssiDbm = rssiToWire(-78.4f);
  pong.pingSnrQuarterDb = snrToWire(-7.25f);
  writePongPayload(pong, p);

  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encode(p, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(PACKET_OVERHEAD + PONG_PAYLOAD_SIZE, n);

  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  PongPayload got;
  TEST_ASSERT_TRUE(readPongPayload(out, got));
  TEST_ASSERT_EQUAL_HEX32(0xC1E2B70C, got.pingSenderId);
  TEST_ASSERT_EQUAL_HEX16(0x0102, got.pingSeq);
  TEST_ASSERT_EQUAL_HEX32(0xDEADBEEF, got.pingTimestampMs);
  TEST_ASSERT_EQUAL_INT8(-78, got.pingRssiDbm);
  TEST_ASSERT_EQUAL_FLOAT(-7.25f, snrFromWire(got.pingSnrQuarterDb));
}

void test_max_payload_round_trips_and_fits_64_bytes() {
  Packet p = makePing();
  p.header.type = MessageType::Pong;  // payload contents are opaque to the codec
  p.payloadLength = MAX_PAYLOAD;
  for (size_t i = 0; i < MAX_PAYLOAD; ++i) p.payload[i] = static_cast<uint8_t>(i * 7);
  uint8_t buf[MAX_PACKET_SIZE];
  TEST_ASSERT_EQUAL_UINT32(64, MAX_PACKET_SIZE);
  const size_t n = encode(p, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(MAX_PACKET_SIZE, n);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(p.payload, out.payload, MAX_PAYLOAD);
}

void test_encode_rejects_invalid_packets() {
  uint8_t buf[MAX_PACKET_SIZE];
  Packet p = makePing();
  p.payloadLength = MAX_PAYLOAD + 1;
  TEST_ASSERT_EQUAL_UINT32(0, encode(p, buf, sizeof(buf)));

  p = makePing();
  p.header.flags = 0x01;
  TEST_ASSERT_EQUAL_UINT32(0, encode(p, buf, sizeof(buf)));

  p = makePing();
  p.header.type = static_cast<MessageType>(0x01);  // reserved, not implemented
  TEST_ASSERT_EQUAL_UINT32(0, encode(p, buf, sizeof(buf)));

  p = makePing();
  TEST_ASSERT_EQUAL_UINT32(0, encode(p, buf, PACKET_OVERHEAD - 1));
  TEST_ASSERT_EQUAL_UINT32(0, encode(p, nullptr, sizeof(buf)));
}

void test_decode_rejects_every_truncation() {
  uint8_t buf[MAX_PACKET_SIZE];
  Packet p = makePing();
  PongPayload pong;
  p.header.type = MessageType::Pong;
  writePongPayload(pong, p);
  const size_t n = encode(p, buf, sizeof(buf));
  Packet out;
  for (size_t len = 0; len < n; ++len) {
    const DecodeResult r = decode(buf, len, out);
    TEST_ASSERT_TRUE_MESSAGE(r == DecodeResult::TooShort || r == DecodeResult::LengthMismatch,
                             decodeResultName(r));
  }
  TEST_ASSERT_EQUAL(DecodeResult::TooShort, decode(nullptr, n, out));
}

void test_decode_rejects_padding_and_oversize() {
  uint8_t buf[MAX_PACKET_SIZE + 8] = {};
  const size_t n = encodedPing(buf);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::LengthMismatch, decode(buf, n + 1, out));
  TEST_ASSERT_EQUAL(DecodeResult::TooLong, decode(buf, MAX_PACKET_SIZE + 1, out));
}

void test_decode_rejects_bad_magic_and_version() {
  uint8_t buf[MAX_PACKET_SIZE];
  Packet out;
  size_t n = encodedPing(buf);
  buf[1] = 'X';
  TEST_ASSERT_EQUAL(DecodeResult::BadMagic, decode(buf, n, out));

  n = encodedPing(buf);
  buf[2] = WIRE_VERSION + 1;
  reseal(buf, n);
  TEST_ASSERT_EQUAL(DecodeResult::UnsupportedVersion, decode(buf, n, out));
}

void test_decode_rejects_payload_length_field_over_max() {
  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encodedPing(buf);
  buf[15] = MAX_PAYLOAD + 1;
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::PayloadTooLong, decode(buf, n, out));
  buf[15] = 0xFF;
  TEST_ASSERT_EQUAL(DecodeResult::PayloadTooLong, decode(buf, n, out));
}

void test_decode_rejects_unknown_type_and_reserved_flags() {
  uint8_t buf[MAX_PACKET_SIZE];
  Packet out;
  size_t n = encodedPing(buf);
  buf[3] = 0x01;  // HELLO range: reserved, not implemented yet
  reseal(buf, n);
  TEST_ASSERT_EQUAL(DecodeResult::UnknownType, decode(buf, n, out));

  n = encodedPing(buf);
  buf[4] = 0x80;
  reseal(buf, n);
  TEST_ASSERT_EQUAL(DecodeResult::ReservedFlags, decode(buf, n, out));
}

void test_every_single_bit_flip_is_rejected() {
  uint8_t good[MAX_PACKET_SIZE];
  Packet p = makePing();
  p.header.type = MessageType::Pong;
  PongPayload pong;
  pong.pingSeq = 77;
  writePongPayload(pong, p);
  const size_t n = encode(p, good, sizeof(good));
  Packet out;
  for (size_t byte = 0; byte < n; ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t buf[MAX_PACKET_SIZE];
      memcpy(buf, good, n);
      buf[byte] ^= static_cast<uint8_t>(1u << bit);
      TEST_ASSERT_NOT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
    }
  }
}

void test_random_input_never_decodes_inconsistently() {
  // Deterministic LCG so failures are reproducible.
  uint32_t state = 12345;
  auto next = [&state]() {
    state = state * 1103515245u + 12345u;
    return static_cast<uint8_t>(state >> 16);
  };
  uint8_t buf[MAX_PACKET_SIZE + 16];
  uint8_t again[MAX_PACKET_SIZE];
  Packet out;
  for (int iter = 0; iter < 20000; ++iter) {
    const size_t len = next() % sizeof(buf);
    for (size_t i = 0; i < len; ++i) buf[i] = next();
    if (iter % 2) {  // half the time start with valid framing, to reach the deeper checks
      buf[0] = MAGIC_0;
      buf[1] = MAGIC_1;
      buf[2] = WIRE_VERSION;
    }
    if (decode(buf, len, out) == DecodeResult::Ok) {
      // Anything accepted must re-encode to exactly the same bytes.
      const size_t n = encode(out, again, sizeof(again));
      TEST_ASSERT_EQUAL_UINT32(len, n);
      TEST_ASSERT_EQUAL_HEX8_ARRAY(buf, again, n);
    }
  }
}

void test_pong_payload_rejects_wrong_type_or_length() {
  Packet p;
  p.header.type = MessageType::Pong;
  PongPayload pong;
  writePongPayload(pong, p);
  PongPayload got;
  p.payloadLength = PONG_PAYLOAD_SIZE - 1;
  TEST_ASSERT_FALSE(readPongPayload(p, got));
  p.payloadLength = PONG_PAYLOAD_SIZE;
  p.header.type = MessageType::Ping;
  TEST_ASSERT_FALSE(readPongPayload(p, got));
  p.payloadLength = 1;
  TEST_ASSERT_FALSE(isValidPing(p));
}

void test_measurements_saturate_on_the_wire() {
  TEST_ASSERT_EQUAL_INT8(-128, rssiToWire(-200.0f));
  TEST_ASSERT_EQUAL_INT8(127, rssiToWire(300.0f));
  TEST_ASSERT_EQUAL_INT8(-128, snrToWire(-40.0f));
  TEST_ASSERT_EQUAL_INT8(127, snrToWire(40.0f));
  TEST_ASSERT_EQUAL_INT8(0, rssiToWire(NAN));
}

// ---- v0.2: ACK_REQUESTED flag and the ACK message ----------------------------------

Packet makeText(const char* text, bool ackRequested) {
  Packet p;
  p.header.type = MessageType::Text;
  p.header.flags = ackRequested ? FLAG_ACK_REQUESTED : 0;
  p.header.senderId = 0xC1E2B358;
  p.header.seq = 0xBEEF;
  p.header.timestampMs = 1000;
  p.payloadLength = static_cast<uint8_t>(strlen(text));
  memcpy(p.payload, text, p.payloadLength);
  return p;
}

void test_text_ack_requested_flag_round_trips() {
  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encode(makeText("hi", true), buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(PACKET_OVERHEAD + 2, n);
  TEST_ASSERT_EQUAL_HEX8(0x72, buf[3]);
  TEST_ASSERT_EQUAL_HEX8(FLAG_ACK_REQUESTED, buf[4]);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  TEST_ASSERT_TRUE(out.ackRequested());
  TEST_ASSERT_EQUAL_MEMORY("hi", out.payload, 2);

  TEST_ASSERT_EQUAL_UINT32(PACKET_OVERHEAD + 2, encode(makeText("hi", false), buf, sizeof(buf)));
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  TEST_ASSERT_FALSE(out.ackRequested());
}

void test_flags_are_checked_per_type() {
  TEST_ASSERT_EQUAL_HEX8(FLAG_ACK_REQUESTED, allowedFlags(MessageType::Text));
  TEST_ASSERT_EQUAL_HEX8(0, allowedFlags(MessageType::Ack));   // never ack an ACK
  TEST_ASSERT_EQUAL_HEX8(0, allowedFlags(MessageType::Ping));
  TEST_ASSERT_EQUAL_HEX8(0, allowedFlags(MessageType::Pong));

  uint8_t buf[MAX_PACKET_SIZE];
  Packet ack;
  ack.header.type = MessageType::Ack;
  writeAckPayload(AckPayload{1, 2, -60, 40}, ack);
  ack.header.flags = FLAG_ACK_REQUESTED;
  TEST_ASSERT_EQUAL_UINT32(0, encode(ack, buf, sizeof(buf)));

  // The same on the decode side: a hand-built ACK that requests an ACK is rejected.
  ack.header.flags = 0;
  const size_t n = encode(ack, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(PACKET_OVERHEAD + ACK_PAYLOAD_SIZE, n);
  buf[4] = FLAG_ACK_REQUESTED;
  reseal(buf, n);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::ReservedFlags, decode(buf, n, out));

  // Undefined bits stay rejected even on TEXT.
  const size_t t = encode(makeText("x", true), buf, sizeof(buf));
  buf[4] = FLAG_ACK_REQUESTED | 0x02;
  reseal(buf, t);
  TEST_ASSERT_EQUAL(DecodeResult::ReservedFlags, decode(buf, t, out));
}

void test_v01_frames_are_rejected_as_unsupported_version() {
  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encodedPing(buf);
  buf[2] = 0x01;
  reseal(buf, n);
  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::UnsupportedVersion, decode(buf, n, out));
}

void test_ack_wire_layout_and_round_trip() {
  Packet ack;
  ack.header.type = MessageType::Ack;
  ack.header.senderId = 0xC1E2B70C;
  ack.header.seq = 7;
  writeAckPayload(AckPayload{0xC1E2B358, 0xBEEF, -65, -6}, ack);  // -6 = -1.5 dB

  uint8_t buf[MAX_PACKET_SIZE];
  const size_t n = encode(ack, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT32(26, n);
  const uint8_t expectedPayload[ACK_PAYLOAD_SIZE] = {0xC1, 0xE2, 0xB3, 0x58, 0xBE, 0xEF,
                                                     static_cast<uint8_t>(-65), static_cast<uint8_t>(-6)};
  TEST_ASSERT_EQUAL_HEX8(0x04, buf[3]);
  TEST_ASSERT_EQUAL_HEX8(0x00, buf[4]);
  TEST_ASSERT_EQUAL_HEX8(ACK_PAYLOAD_SIZE, buf[15]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(expectedPayload, buf + HEADER_SIZE, ACK_PAYLOAD_SIZE);

  Packet out;
  TEST_ASSERT_EQUAL(DecodeResult::Ok, decode(buf, n, out));
  AckPayload a;
  TEST_ASSERT_TRUE(readAckPayload(out, a));
  TEST_ASSERT_EQUAL_HEX32(0xC1E2B358, a.ackedSenderId);
  TEST_ASSERT_EQUAL_HEX16(0xBEEF, a.ackedSeq);
  TEST_ASSERT_EQUAL_INT8(-65, a.rxRssiDbm);
  TEST_ASSERT_EQUAL_INT8(-6, a.rxSnrQuarterDb);
}

void test_ack_payload_rejects_wrong_type_or_length() {
  Packet p;
  p.header.type = MessageType::Ack;
  writeAckPayload(AckPayload{}, p);
  AckPayload a;
  TEST_ASSERT_TRUE(readAckPayload(p, a));
  p.payloadLength = ACK_PAYLOAD_SIZE - 1;
  TEST_ASSERT_FALSE(readAckPayload(p, a));
  p.payloadLength = ACK_PAYLOAD_SIZE + 1;
  TEST_ASSERT_FALSE(readAckPayload(p, a));
  p.payloadLength = ACK_PAYLOAD_SIZE;
  p.header.type = MessageType::Pong;
  TEST_ASSERT_FALSE(readAckPayload(p, a));
}

void test_retransmission_is_byte_identical() {
  // A retry re-sends the stored frame; encoding the same packet twice must agree, so a
  // receiver sees the same (sender, seq, timestamp) and treats the copy as a duplicate.
  uint8_t a[MAX_PACKET_SIZE];
  uint8_t b[MAX_PACKET_SIZE];
  const Packet p = makeText("retry me", true);
  const size_t n = encode(p, a, sizeof(a));
  TEST_ASSERT_EQUAL_UINT32(n, encode(p, b, sizeof(b)));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(a, b, n);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_crc16_standard_check_value);
  RUN_TEST(test_ping_wire_layout_is_exact_and_big_endian);
  RUN_TEST(test_round_trip_ping);
  RUN_TEST(test_round_trip_pong_payload);
  RUN_TEST(test_max_payload_round_trips_and_fits_64_bytes);
  RUN_TEST(test_encode_rejects_invalid_packets);
  RUN_TEST(test_decode_rejects_every_truncation);
  RUN_TEST(test_decode_rejects_padding_and_oversize);
  RUN_TEST(test_decode_rejects_bad_magic_and_version);
  RUN_TEST(test_decode_rejects_payload_length_field_over_max);
  RUN_TEST(test_decode_rejects_unknown_type_and_reserved_flags);
  RUN_TEST(test_every_single_bit_flip_is_rejected);
  RUN_TEST(test_random_input_never_decodes_inconsistently);
  RUN_TEST(test_pong_payload_rejects_wrong_type_or_length);
  RUN_TEST(test_measurements_saturate_on_the_wire);
  RUN_TEST(test_text_ack_requested_flag_round_trips);
  RUN_TEST(test_flags_are_checked_per_type);
  RUN_TEST(test_v01_frames_are_rejected_as_unsupported_version);
  RUN_TEST(test_ack_wire_layout_and_round_trip);
  RUN_TEST(test_ack_payload_rejects_wrong_type_or_length);
  RUN_TEST(test_retransmission_is_byte_identical);
  return UNITY_END();
}
