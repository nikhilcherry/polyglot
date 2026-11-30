// Rolling-window duty-cycle limiter (G.S.R. 853(E) definition: cumulative transmit time
// Ton_cum within an observation interval Tobs, as a percentage).
// Pure C++, time passed in. Every transmission must be checked with allows() and then
// recorded with record() using its actual airtime.
//
// The window is tracked in 60 buckets plus one, and the oldest, partially expired bucket
// is still counted. The limiter therefore over-estimates usage (conservative), never
// under-estimates it. Robust to millis() wrap-around.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace drivelink::link {

class DutyCycleLimiter {
 public:
  static constexpr size_t SLICES = 60;  // window resolution

  DutyCycleLimiter(uint32_t windowMs, uint16_t limitPermille);

  // True if transmitting `airtimeUs` now keeps usage within the limit.
  bool allows(uint32_t airtimeUs, uint32_t nowMs);
  void record(uint32_t airtimeUs, uint32_t nowMs);

  uint64_t usedUs(uint32_t nowMs);
  uint64_t budgetUs() const { return budgetUs_; }
  // Usage of the window in parts per million (10000 ppm = 1%).
  uint32_t usedPpm(uint32_t nowMs);
  uint32_t deniedCount() const { return denied_; }

 private:
  uint64_t monotonicMs(uint32_t nowMs);  // extends millis() to 64 bit across wraps
  void advance(uint64_t sliceIndex);

  uint32_t windowMs_;
  uint32_t sliceMs_;
  uint64_t budgetUs_;
  uint64_t slotUs_[SLICES + 1] = {};
  uint64_t slotIndex_[SLICES + 1] = {};
  bool slotUsed_[SLICES + 1] = {};
  uint32_t lastNowMs_ = 0;
  uint64_t wrapOffsetMs_ = 0;
  bool started_ = false;
  uint32_t denied_ = 0;
};

}  // namespace drivelink::link
