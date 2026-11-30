#include "polyglot/capture_decode.h"

#include <string.h>

#include "polyglot/frame.h"

namespace polyglot {

namespace {

// Longer than any supported header space (5665 us with tolerance) and shorter than any
// supported gap between frames.
constexpr uint32_t FRAME_GAP_US = 5800;

struct Protocol {
  const char* name;
  uint32_t headerMark;
  uint32_t headerSpace;
  uint32_t mark;  // pulse-distance bit mark; unused for pulse width
  uint32_t zero;  // zero space, or zero mark for pulse width
  uint32_t one;   // one space, or one mark for pulse width
  uint8_t bits;
  bool pulseWidth;
  bool repeatMarker;
  uint8_t minFrames;
  bool (*check)(uint64_t value);
};

uint8_t byteAt(uint64_t v, unsigned shift) { return static_cast<uint8_t>(v >> shift); }

bool checkNec(uint64_t v) { return (byteAt(v, 8) ^ byteAt(v, 0)) == 0xFF; }

bool checkSamsung(uint64_t v) { return byteAt(v, 24) == byteAt(v, 16) && checkNec(v); }

bool checkLg(uint64_t v) {
  unsigned sum = 0;
  for (unsigned shift = 4; shift < 20; shift += 4) sum += static_cast<unsigned>(v >> shift) & 0xFu;
  return (sum & 0xFu) == (static_cast<unsigned>(v) & 0xFu);
}

bool checkPanasonic(uint64_t v) {
  return (v >> 32) == 0x4004 && (byteAt(v, 24) ^ byteAt(v, 16) ^ byteAt(v, 8)) == byteAt(v, 0);
}

bool checkNone(uint64_t) { return true; }

constexpr Protocol PROTOCOLS[] = {
    {"NEC", 9000, 4500, 560, 560, 1690, 32, false, true, 1, checkNec},
    {"SAMSUNG", 4500, 4500, 560, 560, 1690, 32, false, false, 1, checkSamsung},
    {"LG", 8500, 4250, 550, 550, 1600, 28, false, true, 1, checkLg},
    {"PANASONIC", 3456, 1728, 432, 432, 1296, 48, false, false, 1, checkPanasonic},
    {"SONY", 2400, 600, 600, 600, 1200, 12, true, false, 2, checkNone},
    {"SONY", 2400, 600, 600, 600, 1200, 15, true, false, 2, checkNone},
    {"SONY", 2400, 600, 600, 600, 1200, 20, true, false, 2, checkNone},
};

// 25% plus 40 us for receiver bias. Zero and one ranges stay separate for every protocol.
bool isNear(uint32_t actual, uint32_t nominal) {
  const uint32_t tolerance = nominal / 4 + 40;
  return actual >= nominal - tolerance && actual <= nominal + tolerance;
}

bool isRepeatMarker(const uint32_t* t, size_t n) {
  return n == 3 && isNear(t[0], 9000) && isNear(t[1], 2250) && isNear(t[2], 560);
}

bool decodeFrame(const Protocol& p, const uint32_t* t, size_t n, uint64_t& value) {
  // Pulse distance ends with a stop mark. Pulse width ends with the last bit's own mark.
  const size_t expected = p.pulseWidth ? 2u + 2u * p.bits - 1u : 2u + 2u * p.bits + 1u;
  if (n != expected || !isNear(t[0], p.headerMark) || !isNear(t[1], p.headerSpace)) return false;
  value = 0;
  for (size_t b = 0; b < p.bits; ++b) {
    const size_t at = 2 + 2 * b;
    uint32_t symbol = t[at];
    if (p.pulseWidth) {
      if (b + 1u < p.bits && !isNear(t[at + 1], p.headerSpace)) return false;
    } else {
      if (!isNear(t[at], p.mark)) return false;
      symbol = t[at + 1];
    }
    const bool one = isNear(symbol, p.one);
    if (one == isNear(symbol, p.zero)) return false;  // neither, or both
    value = (value << 1) | (one ? 1u : 0u);
  }
  if (!p.pulseWidth && !isNear(t[n - 1], p.mark)) return false;
  return p.check(value);
}

// Calls handle(start, length) for each frame. Spaces are at odd indexes, so every frame
// starts with a mark. `count` must be odd. Stops and returns false if handle() does.
template <typename Handler>
bool forEachFrame(const uint32_t* t, size_t count, Handler handle) {
  size_t start = 0;
  for (size_t i = 1; i <= count; i += 2) {
    if (i < count && t[i] < FRAME_GAP_US) continue;
    if (!handle(t + start, i - start)) return false;
    start = i + 1;
  }
  return true;
}

bool decodeAs(const Protocol& p, const uint32_t* t, size_t count, uint64_t& value) {
  size_t frames = 0;
  bool markers = false;
  const bool ok = forEachFrame(t, count, [&](const uint32_t* part, size_t n) {
    if (frames > 0 && p.repeatMarker && isRepeatMarker(part, n)) {
      markers = true;
      return true;
    }
    uint64_t v = 0;
    if (markers || !decodeFrame(p, part, n, v) || (frames > 0 && v != value)) return false;
    value = v;
    ++frames;
    return true;
  });
  return ok && frames >= p.minFrames;
}

}  // namespace

bool sameCode(const DecodedCode& a, const DecodedCode& b) {
  return a.bits == b.bits && a.value == b.value &&
         strncmp(a.proto, b.proto, sizeof(a.proto)) == 0;
}

bool codeValid(const DecodedCode& code) {
  for (const Protocol& p : PROTOCOLS) {
    if (code.bits == p.bits && strncmp(code.proto, p.name, sizeof(code.proto)) == 0) {
      return (code.value >> p.bits) == 0;  // every supported protocol is under 64 bits
    }
  }
  return false;
}

bool acceptsRepeatMarker(const DecodedCode& code) {
  for (const Protocol& p : PROTOCOLS) {
    if (p.repeatMarker && code.bits == p.bits &&
        strncmp(code.proto, p.name, sizeof(code.proto)) == 0) {
      return true;
    }
  }
  return false;
}

DecodeResult decodeExact(const uint32_t* t, size_t count, bool overflow) {
  DecodeResult result;
  // A complete capture starts and ends with a mark, so its length is odd.
  if (t == nullptr || overflow || count > MAX_TIMINGS || count % 2 == 0) return result;
  for (const Protocol& p : PROTOCOLS) {
    uint64_t value = 0;
    if (!decodeAs(p, t, count, value)) continue;
    if (result.kind == DecodeKind::Code) return DecodeResult{};  // ambiguous
    result.kind = DecodeKind::Code;
    strncpy(result.code.proto, p.name, MAX_PROTO_LEN);
    result.code.bits = p.bits;
    result.code.value = value;
  }
  if (result.kind == DecodeKind::None && forEachFrame(t, count, isRepeatMarker)) {
    result.kind = DecodeKind::RepeatMarker;
  }
  return result;
}

}  // namespace polyglot
