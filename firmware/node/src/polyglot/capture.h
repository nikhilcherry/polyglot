// Device-independent capture engine: edges in, complete sequenced captures out.
//
// The interrupt side only pushes edges into an EdgeRing. Everything else happens in
// poll(), which handles at most MAX_EDGES_PER_POLL edges and never waits, so the radio
// keeps its turn in the main loop.
//
// Nothing is dropped quietly. A full edge ring, missed edge, truncated experiment capture,
// full capture queue, exhausted counter or unavailable interval latches captureLoss. Only a
// later successful startExperiment() clears it. Use the engine only from the main loop.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include "polyglot/frame.h"

namespace polyglot {

constexpr size_t CAPTURE_QUEUE = 4;
constexpr size_t MAX_EDGES_PER_POLL = 64;
constexpr uint32_t HARDWARE_COUNT_MODULUS = 30000;  // hardware counter runs 0..29999
// Consecutive moduli are coprime; a missed count can agree with both only after
// 899,970,000 edges. Two transitions per 80 MHz APB clock for four seconds is
// below this bound. Longer unaudited intervals must invalidate the acquisition.
constexpr uint32_t SECOND_COUNT_MODULUS = HARDWARE_COUNT_MODULUS - 1;
constexpr uint64_t MAX_COUNTER_AUDIT_US = 4000000;
constexpr uint32_t AUDIT_SETTLE_US = 2000;  // lets a pending interrupt finish before judging
constexpr size_t EXPERIMENT_ID_LEN = 32;

// `high` is the receiver output after the edge. It idles high; low is a mark.
struct Edge {
  uint64_t atUs = 0;
  bool high = true;
};

// Single producer (interrupt), single consumer (main loop).
template <size_t N>
class EdgeRing {
  static_assert(N >= 2 && (N & (N - 1)) == 0, "size must be a power of two");

 public:
  // Inlined into the interrupt handler so it runs from the handler's own memory.
  inline __attribute__((always_inline)) void push(uint64_t atUs, bool high) {
    const uint32_t head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) >= N) {
      dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    } else {
      items_[head & (N - 1)] = (atUs << 1) | (high ? 1u : 0u);
      head_.store(head + 1, std::memory_order_release);
    }
    seen_.store(seen_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
  }

  bool pop(Edge& out) {
    const uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == head_.load(std::memory_order_acquire)) return false;
    const uint64_t item = items_[tail & (N - 1)];
    tail_.store(tail + 1, std::memory_order_release);
    out.atUs = item >> 1;
    out.high = (item & 1) != 0;
    return true;
  }

  bool empty() const {
    return tail_.load(std::memory_order_relaxed) == head_.load(std::memory_order_acquire);
  }
  uint32_t seen() const { return seen_.load(std::memory_order_acquire); }
  uint32_t dropped() const { return dropped_.load(std::memory_order_acquire); }

 private:
  uint64_t items_[N] = {};
  std::atomic<uint32_t> head_{0};
  std::atomic<uint32_t> tail_{0};
  std::atomic<uint32_t> seen_{0};
  std::atomic<uint32_t> dropped_{0};
};

struct EdgeStatus {
  bool stable = false;         // no edge was recorded while this was read, and none is waiting
  uint32_t seen = 0;           // edges the interrupt handled, dropped ones included
  uint32_t dropped = 0;        // edges the interrupt could not store
  bool hardwareValid = false;  // an independent hardware edge count is available
  uint32_t hardware = 0;       // that count, modulo HARDWARE_COUNT_MODULUS
  uint32_t secondHardware = 0;  // independent residue, modulo SECOND_COUNT_MODULUS
  bool lineHigh = true;        // live level of the receiver output
};

class EdgeSource {
 public:
  virtual ~EdgeSource() = default;
  virtual bool pop(Edge& out) = 0;
  virtual EdgeStatus status() = 0;
  // The engine checks for FIFO loss on both sides of a drain. Hardware
  // sources can read that counter without sampling both PCNT peripherals.
  virtual uint32_t dropped() { return status().dropped; }
};

struct Capture {
  bool inExperiment = false;
  uint32_t seq = 0;  // meaningful only if inExperiment
  uint64_t startMs = 0;
  uint64_t endMs = 0;
  bool overflow = false;     // truncated: the timings are only a prefix
  bool captureLoss = false;  // edges may be missing, or this experiment already lost some
  uint16_t count = 0;
  uint32_t timings[MAX_TIMINGS] = {};
};

// Called synchronously in acquisition order. A consumer observes normal frames
// immediately. Experiment frames also enter the FIFO for ordered USB reporting.
class CaptureObserver {
 public:
  virtual ~CaptureObserver() = default;
  virtual void observeCapture(const Capture& capture) = 0;
};

struct Fence {
  uint32_t seq = 0;
  uint64_t nowMs = 0;
  bool receiverIdle = false;
  bool captureLoss = false;
};

enum class ExperimentResult : uint8_t {
  Ok,
  Pending,      // stop only: a signal is still arriving, so call again next loop
  Busy,         // an experiment is running, or the receiver or queue is not idle
  Unavailable,  // no independent edge count, or the sequence counter is exhausted
  BadId,        // malformed ID, or not the running experiment
};

class CaptureEngine {
 public:
  explicit CaptureEngine(EdgeSource& source, uint32_t initialSeq = 0)
      : source_(source), seq_(initialSeq) {}

  // `capable` means the source supplies an independent hardware edge count. Both of the
  // source's two hardware counts and its ISR count must start at zero.
  void begin(uint64_t nowUs, bool capable, CaptureObserver* observer = nullptr);

  // Read nowUs immediately before calling. Bounded and non-blocking.
  void poll(uint64_t nowUs);

  // Polls, then snapshots. Anything received later starts at or after nowMs. Write all
  // queued captures up to `seq` before the reply that carries this fence.
  Fence fence(uint64_t nowUs);

  // Requires a verified-idle receiver and an empty queue, so no capture crosses the start.
  ExperimentResult startExperiment(const char* id, uint64_t nowUs, Fence& out);

  // Stays in experiment mode and returns Pending until the receiver is verified idle.
  ExperimentResult stopExperiment(const char* id, uint64_t nowUs, Fence& out);

  // For a stop that cannot finish in time. Latches captureLoss: the end is not provable.
  ExperimentResult abortExperiment(const char* id, uint64_t nowUs, Fence& out);

  // Call after anything that can delay the interrupt, such as a flash erase or write. A
  // delayed interrupt can record a wrong time even if the edge count still matches.
  void noteUnavailable();

  // Oldest completed capture, or nullptr. Valid until popFront(), however many polls happen.
  const Capture* front() const { return queued_ > 0 ? &slots_[first_] : nullptr; }
  void popFront();
  size_t queued() const { return queued_; }

  // True while an experiment capture covered by this fence is still queued.
  bool pendingThrough(uint32_t seq) const;

  bool capable() const { return capable_; }
  bool receiverIdle() const { return idle_; }
  bool captureLoss() const { return loss_; }
  uint32_t lossEvents() const { return lossEvents_; }  // goes up with each detected loss
  bool experimentActive() const { return experiment_; }
  // Kept after a stop, so captures still in the queue can be reported under the right ID.
  const char* experimentId() const { return experimentId_; }
  uint32_t seq() const { return seq_; }

 private:
  static constexpr size_t SLOTS = CAPTURE_QUEUE + 1;  // queued captures + the one in progress

  Capture& current() { return slots_[(first_ + queued_) % SLOTS]; }
  void latchLoss();
  void checkDropped();
  void onEdge(const Edge& edge);
  void startCapture(const Edge& edge);
  void append(uint64_t duration);
  void complete();
  void audit(uint64_t nowUs);
  Fence snapshot(uint64_t nowUs) const;

  EdgeSource& source_;
  CaptureObserver* observer_ = nullptr;
  Capture slots_[SLOTS];
  size_t first_ = 0;
  size_t queued_ = 0;

  bool capable_ = false;
  bool active_ = false;     // a capture is in progress
  bool truncated_ = false;  // it can't take any more timings; just wait for its end
  bool lineHigh_ = true;
  bool idle_ = false;
  bool tainted_ = false;  // a loss happened since the receiver was last verified idle
  bool loss_ = false;
  uint32_t lossEvents_ = 0;
  uint64_t lastEdgeUs_ = 0;

  uint32_t droppedSeen_ = 0;
  uint32_t auditSeen_ = 0;
  uint32_t auditHardware_ = 0;
  uint32_t auditSecondHardware_ = 0;
  uint64_t lastAuditUs_ = 0;
  bool mismatch_ = false;
  uint32_t mismatchSeen_ = 0;
  uint64_t mismatchSinceUs_ = 0;

  bool experiment_ = false;
  char experimentId_[EXPERIMENT_ID_LEN + 1] = {};
  uint32_t seq_ = 0;
};

}  // namespace polyglot
