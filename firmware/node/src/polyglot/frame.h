// Integer-only pulse-distance framing (docs/CONTRACTS.md, profile version 1).
// No Arduino dependency and no allocation. Must agree with polyglot.predict.frame().
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace polyglot {

constexpr size_t MAX_TIMINGS = 1023;
constexpr size_t MAX_PARTS = 8;
constexpr size_t MAX_FRAME_BITS = 512;
constexpr size_t MAX_FRAME_BYTES = MAX_FRAME_BITS / 8;
constexpr uint32_t CAPTURE_IDLE_US = 50000;  // silence that ends an acquisition

// Inclusive bounds in microseconds.
struct Window {
  uint32_t lo = 0;
  uint32_t hi = 0;
  bool contains(uint32_t v) const { return v >= lo && v <= hi; }
};

struct PartSpec {
  uint16_t bits = 0;
  bool header = false;
  bool stop = false;
  Window headerMark;
  Window headerSpace;
};

struct Profile {
  Window mark;
  Window zero;
  Window one;
  Window gap;
  uint8_t partCount = 0;
  PartSpec parts[MAX_PARTS];
};

// Bits in acquisition order, first bit at bit 7 of data[0]. Unused low bits are zero.
// Parts are packed together only after every boundary has been checked.
struct FramedBits {
  uint8_t partCount = 0;
  uint16_t partBits[MAX_PARTS] = {};
  uint16_t totalBits = 0;
  uint8_t data[MAX_FRAME_BYTES] = {};
};

// Checks every structural and timing-separation rule. frame() calls it too.
bool profileValid(const Profile& profile);

size_t totalBits(const Profile& profile);

// Exact number of raw durations the profile describes, separators included.
size_t rawLength(const Profile& profile);

// timings[0] is a mark; entries alternate mark/space. Returns false (and leaves `out`
// empty) for anything that is not exactly the declared shape.
bool frame(const uint32_t* timings, size_t count, bool overflow, const Profile& profile,
           FramedBits& out);

}  // namespace polyglot
