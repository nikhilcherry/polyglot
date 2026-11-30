#include "polyglot/frame.h"

namespace polyglot {

namespace {

bool ordered(const Window& w) { return w.lo > 0 && w.lo <= w.hi; }
bool isZero(const Window& w) { return w.lo == 0 && w.hi == 0; }

}  // namespace

size_t totalBits(const Profile& p) {
  size_t n = 0;
  for (size_t i = 0; i < p.partCount && i < MAX_PARTS; ++i) n += p.parts[i].bits;
  return n;
}

size_t rawLength(const Profile& p) {
  if (p.partCount == 0) return 0;
  size_t n = p.partCount - 1u;  // one gap space between adjacent parts
  for (size_t i = 0; i < p.partCount && i < MAX_PARTS; ++i) {
    const PartSpec& part = p.parts[i];
    n += (part.header ? 2u : 0u) + 2u * part.bits + (part.stop ? 1u : 0u);
  }
  return n;
}

bool profileValid(const Profile& p) {
  if (!ordered(p.mark) || !ordered(p.zero) || !ordered(p.one) || !ordered(p.gap)) return false;
  if (p.zero.hi >= p.one.lo || p.one.hi >= p.gap.lo || p.gap.hi >= CAPTURE_IDLE_US) return false;
  // Cross-products, so no division rounding. Centre = (lo + hi) / 2.
  const uint64_t zeroSum = static_cast<uint64_t>(p.zero.lo) + p.zero.hi;
  const uint64_t oneSum = static_cast<uint64_t>(p.one.lo) + p.one.hi;
  if (8u * static_cast<uint64_t>(p.one.lo - p.zero.hi) < zeroSum) return false;  // band >= centre/4
  if (2u * oneSum < 3u * zeroSum) return false;                                  // ratio >= 1.5

  if (p.partCount < 1 || p.partCount > MAX_PARTS) return false;
  for (size_t i = 0; i < p.partCount; ++i) {
    const PartSpec& part = p.parts[i];
    if (part.bits == 0) return false;
    if (part.header) {
      if (!ordered(part.headerMark) || !ordered(part.headerSpace)) return false;
    } else if (!isZero(part.headerMark) || !isZero(part.headerSpace)) {
      return false;
    }
    // The gap between parts is a space, so the part before it has to end with a mark.
    if (i + 1u < p.partCount && !part.stop) return false;
  }
  return totalBits(p) <= MAX_FRAME_BITS && rawLength(p) <= MAX_TIMINGS;
}

bool frame(const uint32_t* t, size_t count, bool overflow, const Profile& p, FramedBits& out) {
  out = FramedBits{};
  if (t == nullptr || overflow || count == 0 || count > MAX_TIMINGS) return false;
  if (!profileValid(p) || count != rawLength(p)) return false;

  // The length check above bounds every read below.
  FramedBits result;
  size_t at = 0;
  size_t bit = 0;
  for (size_t i = 0; i < p.partCount; ++i) {
    const PartSpec& part = p.parts[i];
    if (i > 0 && !p.gap.contains(t[at++])) return false;
    if (part.header) {
      if (!part.headerMark.contains(t[at++])) return false;
      if (!part.headerSpace.contains(t[at++])) return false;
    }
    for (size_t b = 0; b < part.bits; ++b, ++bit) {
      if (!p.mark.contains(t[at++])) return false;
      const uint32_t space = t[at++];
      if (p.one.contains(space)) {
        result.data[bit / 8] |= static_cast<uint8_t>(0x80u >> (bit % 8));
      } else if (!p.zero.contains(space)) {
        return false;  // rejection band, gap or noise
      }
    }
    if (part.stop && !p.mark.contains(t[at++])) return false;
    result.partBits[i] = part.bits;
  }
  if (at != count) return false;
  result.partCount = p.partCount;
  result.totalBits = static_cast<uint16_t>(bit);
  out = result;
  return true;
}

}  // namespace polyglot
