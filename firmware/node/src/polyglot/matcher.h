// PGM version 1 temperature matcher: validation and exact whole-signal comparison.
// Node A never solves patterns or computes checksums; it only compares complete signals.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "polyglot/frame.h"

namespace polyglot {

constexpr uint8_t FIRST_MATCHER_SLOT = 33;
constexpr size_t MATCHER_SLOTS = 4;
constexpr size_t MAX_MATCHER_ROWS = 16;
constexpr size_t MAX_MATCHER_BYTES = 1246;

struct Matcher {
  Profile profile;
  uint8_t rowCount = 0;  // 0 = not loaded, never matches
  uint8_t rowBytes = 0;
  int16_t temperatures[MAX_MATCHER_ROWS] = {};
  uint8_t rows[MAX_MATCHER_ROWS][MAX_FRAME_BYTES] = {};
};

// Strict parse: exact length, known version and flags, valid profile, ascending
// temperatures, zero padding and no duplicate signal. `out` is cleared on failure.
// About 1.3 KB, so keep Matcher objects static rather than on the stack.
bool parseMatcher(const uint8_t* data, size_t length, Matcher& out);

// True only if every timing, part boundary and bit agrees with one row.
bool matchTemperature(const Matcher& matcher, const uint32_t* timings, size_t count, bool overflow,
                      int16_t& temperature);

// Result over all four slots. Bit 0 of `mask` is slot 33.
struct MatcherHits {
  uint8_t mask = 0;
  int16_t temperature = 0;
};

// Null or empty slots are skipped. If loaded matchers disagree about the temperature of
// this signal, the signal is ambiguous and the result is empty.
MatcherHits matchAll(const Matcher* const (&slots)[MATCHER_SLOTS], const uint32_t* timings,
                     size_t count, bool overflow);

}  // namespace polyglot
