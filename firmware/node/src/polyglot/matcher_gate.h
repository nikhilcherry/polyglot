// Press gate: turns captures into at most one rule per physical press.
//
// Captures less than 700 ms apart (next start - previous end) belong to one press. Nothing
// is decided until that silence has passed, so repeats, split signals and held buttons
// can't fire early or twice. Every capture extends the silence, even an ignored one.
// The exact code and the matcher are checked separately: if a later frame disagrees with
// one, only that candidate is dropped. The lowest enabled matching rule ID then runs once.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "polyglot/capture.h"
#include "polyglot/capture_decode.h"
#include "polyglot/matcher.h"

namespace polyglot {

constexpr uint32_t SILENCE_MS = 700;
constexpr uint32_t DECISION_MAX_AGE_MS = 1000;  // a decision older than this never runs
constexpr size_t EXACT_SLOTS = 32;

// Read-only view of the verified store. Null entries are empty slots.
struct TriggerTable {
  const DecodedCode* codes[EXACT_SLOTS] = {};       // [0] is slot 1
  const Matcher* matchers[MATCHER_SLOTS] = {};      // [0] is slot 33
  uint32_t generation = 0;                          // must change with every store change
};

struct RuleRef {
  uint8_t id = 0;
  uint8_t trigger = 0;  // 1-36
  bool enabled = false;
};

struct Observation {
  uint64_t startMs = 0;
  uint64_t endMs = 0;
  bool usable = false;  // complete, no loss, and not captured in experiment mode
  DecodeResult exact;
  uint32_t exactMask = 0;  // bit 0 is slot 1
  MatcherHits matchers;
  uint32_t generation = 0;
};

// Bounded CPU work, no waiting and no allocation.
Observation analyse(const Capture& capture, const TriggerTable& table);

// What to report for a capture. `hasCode` is false for signals that were not decoded.
struct PressReport {
  bool hasCode = false;
  bool repeat = false;
  DecodedCode code;
};

class PressGate {
 public:
  // Call at boot. A signal within 700 ms of this can't trigger anything, because we don't
  // know whether it continues an earlier press.
  void begin(uint64_t nowMs) { block(nowMs); }

  // Cancels the current press and restarts the silence. Call it when lossEvents() changes,
  // when an experiment starts or stops, and when the rules are reset.
  void block(uint64_t nowMs);

  // Call once for every capture, in order, experiment captures included.
  PressReport observe(const Observation& observation);

  // Returns a rule ID to run once, or 0. `quiet` must mean that the receiver is verified
  // idle and every completed capture has been observed. A busy or disconnected link must
  // drop the returned rule, never save it for later.
  uint8_t poll(uint64_t nowMs, bool quiet, uint32_t generation, const RuleRef* rules,
               size_t ruleCount);

 private:
  void close();

  bool open_ = false;
  bool tainted_ = false;
  bool exactOk_ = false;
  DecodedCode code_;
  uint32_t exactMask_ = 0;
  MatcherHits matchers_;
  uint32_t generation_ = 0;
  uint64_t lastEndMs_ = 0;

  bool ready_ = false;
  uint32_t readyExact_ = 0;
  uint8_t readyMatchers_ = 0;
  uint32_t readyGeneration_ = 0;
  uint64_t readyAtMs_ = 0;
};

}  // namespace polyglot
