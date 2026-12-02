#include "polyglot/ac_ir.h"

namespace polyglot {
namespace {
constexpr size_t AC_FRAME = 2 + 2 * 48 + 1;  // header, 48 mark/space pairs, footer

bool within(uint32_t value, uint32_t low, uint32_t high) { return value >= low && value <= high; }
}  // namespace

bool acDecode(const Capture& c, uint32_t& state) {
  // IR receivers lengthen marks and shorten spaces, so the windows are wide. The inverted
  // bytes catch a misread bit.
  if (c.overflow || c.captureLoss || c.count < AC_FRAME || !within(c.timings[0], 3700, 5700) ||
      !within(c.timings[1], 3400, 5400))
    return false;
  uint32_t value = 0;
  for (size_t byte = 0; byte < 3; ++byte) {
    uint32_t pair = 0;
    for (size_t bit = 0; bit < 16; ++bit) {
      const size_t at = 2 + 2 * (byte * 16 + bit);
      const uint32_t space = c.timings[at + 1];
      const bool one = within(space, 1150, 2150);
      if (!within(c.timings[at], 250, 950) || (!one && !within(space, 200, 950))) return false;
      pair = (pair << 1) | (one ? 1u : 0u);
    }
    if (((pair >> 8) ^ (pair & 0xFF)) != 0xFF) return false;
    value = (value << 8) | (pair >> 8);
  }
  if (!within(c.timings[AC_FRAME - 1], 250, 950)) return false;
  state = value;
  return true;
}

void AcMonitor::observe(const Capture& capture) {
  ++captures;
  lastCount = capture.count;
  if (acDecode(capture, seenState)) seen = true;
}

}  // namespace polyglot
