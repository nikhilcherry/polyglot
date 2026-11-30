#pragma once
#include <atomic>
#include <cstdint>

namespace polyglot {

// Wi-Fi events have one writer on the Arduino event task. The radio task reads
// a consistent snapshot and pins its generation for the life of an action.
class WizConnection {
 public:
  void update(uint32_t ip, uint32_t subnet, uint32_t now) {
    ++generation_;
    settledGeneration_ = 1;  // odd values never identify a stable topology
    ip_ = ip;
    subnet_ = subnet;
    changedAt_ = now;
    ++generation_;
  }

  struct Snapshot { uint32_t generation, ip, subnet; };
  template <typename Clock>
  bool read(Clock now, bool active, uint32_t expected, Snapshot& out) const {
    out.generation = generation_.load();
    out.ip = ip_.load();
    out.subnet = subnet_.load();
    const uint32_t changed = changedAt_.load();
    if (!out.ip || !out.subnet || (out.generation & 1) ||
        (active && out.generation != expected)) return false;
    if (settledGeneration_.load() != out.generation) {
      if (static_cast<uint32_t>(now()) - changed < 2000) return false;
      settledGeneration_.store(out.generation);
    }
    return generation_.load() == out.generation;
  }
 private:
  mutable std::atomic<uint32_t> settledGeneration_{1};
  std::atomic<uint32_t> generation_{0}, ip_{0}, subnet_{0}, changedAt_{0};
};
}
