#include "duty_cycle.h"

namespace drivelink::link {

DutyCycleLimiter::DutyCycleLimiter(uint32_t windowMs, uint16_t limitPermille)
    : windowMs_(windowMs),
      sliceMs_(windowMs / SLICES ? windowMs / SLICES : 1),
      budgetUs_(static_cast<uint64_t>(windowMs) * 1000ull * limitPermille / 1000ull) {}

uint64_t DutyCycleLimiter::monotonicMs(uint32_t nowMs) {
  if (started_ && nowMs < lastNowMs_) wrapOffsetMs_ += (1ull << 32);
  started_ = true;
  lastNowMs_ = nowMs;
  return wrapOffsetMs_ + nowMs;
}

void DutyCycleLimiter::advance(uint64_t sliceIndex) {
  // Drop slices older than the window (SLICES + 1 slices are kept and counted).
  for (size_t i = 0; i <= SLICES; ++i) {
    if (slotUsed_[i] && slotIndex_[i] + SLICES < sliceIndex) {
      slotUsed_[i] = false;
      slotUs_[i] = 0;
    }
  }
}

uint64_t DutyCycleLimiter::usedUs(uint32_t nowMs) {
  const uint64_t slice = monotonicMs(nowMs) / sliceMs_;
  advance(slice);
  uint64_t total = 0;
  for (size_t i = 0; i <= SLICES; ++i) {
    if (slotUsed_[i]) total += slotUs_[i];
  }
  return total;
}

bool DutyCycleLimiter::allows(uint32_t airtimeUs, uint32_t nowMs) {
  const bool ok = usedUs(nowMs) + airtimeUs <= budgetUs_;
  if (!ok) denied_++;
  return ok;
}

void DutyCycleLimiter::record(uint32_t airtimeUs, uint32_t nowMs) {
  const uint64_t slice = monotonicMs(nowMs) / sliceMs_;
  advance(slice);
  const size_t pos = static_cast<size_t>(slice % (SLICES + 1));
  if (!slotUsed_[pos] || slotIndex_[pos] != slice) {
    slotUsed_[pos] = true;
    slotIndex_[pos] = slice;
    slotUs_[pos] = 0;
  }
  slotUs_[pos] += airtimeUs;
}

uint32_t DutyCycleLimiter::usedPpm(uint32_t nowMs) {
  const uint64_t windowUs = static_cast<uint64_t>(windowMs_) * 1000ull;
  return static_cast<uint32_t>(usedUs(nowMs) * 1000000ull / windowUs);
}

}  // namespace drivelink::link
