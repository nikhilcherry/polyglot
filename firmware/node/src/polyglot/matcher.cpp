#include "polyglot/matcher.h"

#include <string.h>

namespace polyglot {

namespace {

// Bounds-checked big-endian reader. After one failed read every later read fails.
class Reader {
 public:
  Reader(const uint8_t* data, size_t length) : data_(data), left_(length) {}

  uint32_t number(size_t width) {
    const uint8_t* p = take(width);
    if (p == nullptr) return 0;
    uint32_t v = 0;
    for (size_t i = 0; i < width; ++i) v = (v << 8) | p[i];
    return v;
  }
  Window window() {
    Window w;
    w.lo = number(4);
    w.hi = number(4);
    return w;
  }
  const uint8_t* take(size_t n) {
    if (!ok_ || n > left_) {
      ok_ = false;
      return nullptr;
    }
    const uint8_t* p = data_;
    data_ += n;
    left_ -= n;
    return p;
  }
  bool ok() const { return ok_; }
  bool finished() const { return ok_ && left_ == 0; }

 private:
  const uint8_t* data_;
  size_t left_;
  bool ok_ = true;
};

bool parseInto(const uint8_t* data, size_t length, Matcher& m) {
  if (data == nullptr || length == 0 || length > MAX_MATCHER_BYTES) return false;
  Reader in(data, length);
  const uint8_t* magic = in.take(3);
  if (magic == nullptr || memcmp(magic, "PGM", 3) != 0) return false;
  if (in.number(1) != 1) return false;
  const uint32_t parts = in.number(1);
  if (!in.ok() || parts < 1 || parts > MAX_PARTS) return false;

  Profile& p = m.profile;
  p.partCount = static_cast<uint8_t>(parts);
  p.mark = in.window();
  p.zero = in.window();
  p.one = in.window();
  p.gap = in.window();
  for (size_t i = 0; i < parts; ++i) {
    PartSpec& part = p.parts[i];
    part.bits = static_cast<uint16_t>(in.number(2));
    const uint32_t flags = in.number(1);
    if (flags > 3) return false;
    part.header = (flags & 1) != 0;
    part.stop = (flags & 2) != 0;
    part.headerMark = in.window();
    part.headerSpace = in.window();
  }
  if (!in.ok() || !profileValid(p)) return false;

  const uint32_t rows = in.number(1);
  if (!in.ok() || rows < 1 || rows > MAX_MATCHER_ROWS) return false;
  const size_t bits = totalBits(p);
  const size_t bytes = (bits + 7) / 8;
  const uint8_t padding = bits % 8 == 0 ? uint8_t{0} : static_cast<uint8_t>(0xFFu >> (bits % 8));
  m.rowBytes = static_cast<uint8_t>(bytes);
  for (size_t i = 0; i < rows; ++i) {
    // Two's complement without an implementation-defined narrowing conversion.
    const int32_t wide = static_cast<int32_t>(in.number(2));
    const int16_t temperature = static_cast<int16_t>(wide >= 0x8000 ? wide - 0x10000 : wide);
    const uint8_t* row = in.take(bytes);
    if (row == nullptr) return false;
    if (i > 0 && temperature <= m.temperatures[i - 1]) return false;
    if ((row[bytes - 1] & padding) != 0) return false;
    for (size_t j = 0; j < i; ++j) {
      if (memcmp(m.rows[j], row, bytes) == 0) return false;
    }
    m.temperatures[i] = temperature;
    memcpy(m.rows[i], row, bytes);
  }
  if (!in.finished()) return false;
  m.rowCount = static_cast<uint8_t>(rows);  // last: the object only becomes usable here
  return true;
}

// Cleared in place: a temporary Matcher would cost 1.3 KB of task stack.
void clear(Matcher& m) {
  m.profile = Profile{};
  m.rowCount = 0;
  m.rowBytes = 0;
  memset(m.temperatures, 0, sizeof(m.temperatures));
  memset(m.rows, 0, sizeof(m.rows));
}

}  // namespace

bool parseMatcher(const uint8_t* data, size_t length, Matcher& out) {
  clear(out);
  if (parseInto(data, length, out)) return true;
  clear(out);
  return false;
}

bool matchTemperature(const Matcher& m, const uint32_t* timings, size_t count, bool overflow,
                      int16_t& temperature) {
  if (m.rowCount == 0 || m.rowCount > MAX_MATCHER_ROWS) return false;
  FramedBits bits;
  if (!frame(timings, count, overflow, m.profile, bits)) return false;
  if ((bits.totalBits + 7u) / 8u != m.rowBytes) return false;
  for (size_t i = 0; i < m.rowCount; ++i) {
    if (memcmp(m.rows[i], bits.data, m.rowBytes) == 0) {
      temperature = m.temperatures[i];
      return true;
    }
  }
  return false;
}

MatcherHits matchAll(const Matcher* const (&slots)[MATCHER_SLOTS], const uint32_t* timings,
                     size_t count, bool overflow) {
  MatcherHits hits;
  for (size_t i = 0; i < MATCHER_SLOTS; ++i) {
    int16_t temperature = 0;
    if (slots[i] == nullptr || !matchTemperature(*slots[i], timings, count, overflow, temperature)) {
      continue;
    }
    if (hits.mask != 0 && hits.temperature != temperature) return MatcherHits{};
    hits.mask |= static_cast<uint8_t>(1u << i);
    hits.temperature = temperature;
  }
  return hits;
}

}  // namespace polyglot
