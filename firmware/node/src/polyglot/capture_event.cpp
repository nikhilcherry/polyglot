#include "polyglot/capture_event.h"

#include <string.h>

namespace polyglot {

namespace {

// Bounded text builder. It avoids printf, so 64-bit output doesn't depend on the libc.
class Text {
 public:
  Text(char* out, size_t capacity) : out_(out), capacity_(capacity) {}

  Text& add(const char* s) {
    while (*s != '\0') put(*s++);
    return *this;
  }
  Text& add(uint64_t v) {
    char digits[20];
    size_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v != 0);
    while (n > 0) put(digits[--n]);
    return *this;
  }
  Text& add(bool v) { return add(v ? "true" : "false"); }
  Text& addHex(uint64_t v, size_t digits) {
    while (digits > 0) put("0123456789ABCDEF"[(v >> (4 * --digits)) & 0xF]);
    return *this;
  }

  // Length written, or 0 if it (and the terminator) didn't fit.
  size_t finish() {
    if (capacity_ == 0) return 0;
    if (full_) {
      out_[0] = '\0';
      return 0;
    }
    out_[length_] = '\0';
    return length_;
  }

 private:
  void put(char c) {
    if (length_ + 1 >= capacity_) {
      full_ = true;
    } else {
      out_[length_++] = c;
    }
  }
  char* out_;
  size_t capacity_;
  size_t length_ = 0;
  bool full_ = false;
};

bool isId(const char* s) {
  if (s == nullptr) return false;
  for (size_t i = 0; i < EXPERIMENT_ID_LEN; ++i) {
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
  }
  return s[EXPERIMENT_ID_LEN] == '\0';
}

}  // namespace

bool RawEventEncoder::begin(const Capture& c, const char* boot, const char* experiment) {
  if (busy() || !isId(boot) || !isId(experiment)) return false;
  if (!c.inExperiment || c.seq == 0 || c.count == 0 || c.count > MAX_TIMINGS) return false;
  Text text(chunk_, sizeof(chunk_));
  text.add("{\"ev\":\"raw\",\"boot\":\"").add(boot);
  text.add("\",\"experiment\":\"").add(experiment);
  text.add("\",\"seq\":").add(static_cast<uint64_t>(c.seq));
  text.add(",\"start_ms\":").add(c.startMs);
  text.add(",\"end_ms\":").add(c.endMs);
  text.add(",\"timings\":[");
  chunkLen_ = text.finish();
  if (chunkLen_ == 0) return false;
  chunkAt_ = 0;
  next_ = 0;
  stage_ = Stage::Timings;
  capture_ = &c;
  return true;
}

void RawEventEncoder::refill() {
  chunkAt_ = 0;
  chunkLen_ = 0;
  Text text(chunk_, sizeof(chunk_));
  if (stage_ == Stage::Timings) {
    // At most 11 bytes per timing, so 16 always fit.
    for (size_t i = 0; i < 16 && next_ < capture_->count; ++i, ++next_) {
      if (next_ > 0) text.add(",");
      text.add(static_cast<uint64_t>(capture_->timings[next_]));
    }
    if (next_ == capture_->count) stage_ = Stage::Tail;
    chunkLen_ = text.finish();
  } else if (stage_ == Stage::Tail) {
    text.add("],\"overflow\":").add(capture_->overflow);
    text.add(",\"capture_loss\":").add(capture_->captureLoss).add("}\n");
    chunkLen_ = text.finish();
    stage_ = Stage::Finished;
  } else {
    capture_ = nullptr;
  }
}

size_t RawEventEncoder::read(char* out, size_t capacity) {
  size_t written = 0;
  while (capture_ != nullptr && written < capacity) {
    if (chunkAt_ == chunkLen_) {
      refill();
      continue;
    }
    size_t n = chunkLen_ - chunkAt_;
    if (n > capacity - written) n = capacity - written;
    memcpy(out + written, chunk_ + chunkAt_, n);
    chunkAt_ += n;
    written += n;
  }
  // Release the capture with the last byte instead of on one more call.
  if (capture_ != nullptr && stage_ == Stage::Finished && chunkAt_ == chunkLen_) capture_ = nullptr;
  return written;
}

size_t formatCodeValue(const DecodedCode& code, char* out, size_t capacity) {
  if (!codeValid(code)) return 0;
  Text text(out, capacity);
  return text.add("0x").addHex(code.value, (code.bits + 3u) / 4u).finish();
}

size_t encodeRxEvent(const Capture& c, const DecodedCode& code, bool repeat, char* out,
                     size_t capacity) {
  char value[20];
  if (formatCodeValue(code, value, sizeof(value)) == 0) return 0;
  Text text(out, capacity);
  text.add("{\"ev\":\"rx\",\"node\":\"A\",\"start_ms\":").add(c.startMs);
  text.add(",\"end_ms\":").add(c.endMs).add(",\"seq\":");
  if (c.inExperiment) {
    text.add(static_cast<uint64_t>(c.seq));
  } else {
    text.add("null");
  }
  text.add(",\"repeat\":").add(repeat);
  text.add(",\"code\":{\"proto\":\"").add(code.proto);
  text.add("\",\"bits\":").add(static_cast<uint64_t>(code.bits));
  text.add(",\"value\":\"").add(value).add("\"}}\n");
  return text.finish();
}

size_t encodeCaptureLossEvent(char* out, size_t capacity) {
  Text text(out, capacity);
  return text.add("{\"ev\":\"error\",\"error\":\"capture_loss\"}\n").finish();
}

}  // namespace polyglot
