// JSON lines for capture events. RawEventEncoder streams one raw event in chunks, so a full
// 1023-timing line never needs a 16 KB buffer or a blocking write.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "polyglot/capture.h"
#include "polyglot/capture_decode.h"

namespace polyglot {

constexpr size_t MAX_EVENT_LINE = 16384;

class RawEventEncoder {
 public:
  // `boot` and `experiment` must be 32 lowercase hex characters. The capture must be an
  // experiment capture and stay valid while busy(). Returns false if anything is wrong.
  bool begin(const Capture& capture, const char* boot, const char* experiment);

  // Copies up to `capacity` more bytes, the final "\n" included. No terminator is added.
  // Pass no more than the serial port can accept now. Returns 0 when there is no more.
  size_t read(char* out, size_t capacity);

  // True between begin() and the last byte. Nothing else may write to the port meanwhile.
  bool busy() const { return capture_ != nullptr; }

 private:
  enum class Stage : uint8_t { Timings, Tail, Finished };
  void refill();

  const Capture* capture_ = nullptr;
  Stage stage_ = Stage::Finished;
  size_t next_ = 0;
  char chunk_[256] = {};
  size_t chunkLen_ = 0;
  size_t chunkAt_ = 0;
};

// Complete lines ending in "\n", plus a terminator. They return the length without the
// terminator, or 0 if the event is invalid or doesn't fit. 256 bytes is always enough.
size_t encodeRxEvent(const Capture& capture, const DecodedCode& code, bool repeat, char* out,
                     size_t capacity);
size_t encodeCaptureLossEvent(char* out, size_t capacity);

// "0x" and exactly ceil(bits/4) uppercase hex digits. Returns 0 if invalid or too long.
size_t formatCodeValue(const DecodedCode& code, char* out, size_t capacity);

}  // namespace polyglot
