// Exact-code decoding for a fixed set of button protocols, from a complete raw capture.
// There is no UNKNOWN value and no hash fallback: anything else is simply not decoded.
//
//   NEC 32        command byte and its complement are checked; repeat marker supported
//   SAMSUNG 32    duplicated address and complemented command are checked
//   LG 28         nibble checksum is checked; NEC-style repeat marker supported
//   PANASONIC 48  manufacturer 0x4004 and XOR check byte are checked
//   SONY 12/15/20 has no check bits, so one capture must hold at least two equal frames
//
// Values hold the bits in acquisition order, first bit most significant. Toggling
// protocols such as RC5 and RC6 are not supported: their value changes on every press.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace polyglot {

constexpr size_t MAX_PROTO_LEN = 24;

struct DecodedCode {
  char proto[MAX_PROTO_LEN + 1] = {};
  uint8_t bits = 0;
  uint64_t value = 0;
};

bool sameCode(const DecodedCode& a, const DecodedCode& b);

// Field rules only: a name this decoder can produce, its exact bit count, and no value
// bits above that count.
bool codeValid(const DecodedCode& code);

enum class DecodeKind : uint8_t {
  None,
  Code,
  RepeatMarker,  // only NEC-style "still held" markers; carries no value of its own
};

struct DecodeResult {
  DecodeKind kind = DecodeKind::None;
  DecodedCode code;  // valid only for Code
};

// Every frame in the capture must agree. Mixed, partial or trailing data gives None, and
// so does data that fits more than one protocol.
DecodeResult decodeExact(const uint32_t* timings, size_t count, bool overflow);

// True if a RepeatMarker can continue a press of this code.
bool acceptsRepeatMarker(const DecodedCode& code);

}  // namespace polyglot
