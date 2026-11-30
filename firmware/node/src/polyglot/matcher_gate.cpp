#include "polyglot/matcher_gate.h"

namespace polyglot {

Observation analyse(const Capture& c, const TriggerTable& table) {
  Observation o;
  o.startMs = c.startMs;
  o.endMs = c.endMs;
  o.usable = !c.overflow && !c.captureLoss && !c.inExperiment;
  o.generation = table.generation;
  const bool damaged = c.overflow || c.captureLoss;
  o.exact = decodeExact(c.timings, c.count, damaged);
  if (o.exact.kind == DecodeKind::Code) {
    for (size_t i = 0; i < EXACT_SLOTS; ++i) {
      if (table.codes[i] != nullptr && sameCode(*table.codes[i], o.exact.code)) {
        o.exactMask |= static_cast<uint32_t>(1) << i;
      }
    }
  }
  o.matchers = matchAll(table.matchers, c.timings, c.count, damaged);
  return o;
}

void PressGate::block(uint64_t nowMs) {
  if (nowMs > lastEndMs_) lastEndMs_ = nowMs;
  open_ = true;
  tainted_ = true;
  exactOk_ = false;
  ready_ = false;
}

void PressGate::close() {
  open_ = false;
  if (tainted_) return;
  const uint32_t exact = exactOk_ ? exactMask_ : 0;
  if (exact == 0 && matchers_.mask == 0) return;
  ready_ = true;
  readyExact_ = exact;
  readyMatchers_ = matchers_.mask;
  readyGeneration_ = generation_;
  readyAtMs_ = lastEndMs_ + SILENCE_MS;
}

PressReport PressGate::observe(const Observation& o) {
  PressReport report;
  const bool newPress = o.startMs >= lastEndMs_ + SILENCE_MS;
  if (newPress) {
    if (open_) close();  // the silence passed before poll() got to run
    open_ = true;
    tainted_ = !o.usable;
    exactOk_ = o.exact.kind == DecodeKind::Code;
    code_ = o.exact.code;
    exactMask_ = o.exactMask;
    matchers_ = o.matchers;
    generation_ = o.generation;
    report.hasCode = exactOk_;
    report.code = code_;
  } else {
    if (!open_) {
      open_ = true;
      tainted_ = true;
      exactOk_ = false;
    }
    if (!o.usable || o.generation != generation_ || o.startMs < lastEndMs_) tainted_ = true;

    const bool sameButton =
        exactOk_ && ((o.exact.kind == DecodeKind::Code && sameCode(code_, o.exact.code)) ||
                     (o.exact.kind == DecodeKind::RepeatMarker && acceptsRepeatMarker(code_)));
    if (sameButton) {
      report.hasCode = true;
      report.repeat = true;
      report.code = code_;
    } else if (o.exact.kind == DecodeKind::Code) {
      report.hasCode = true;
      report.code = o.exact.code;
    }
    exactOk_ = sameButton;
    if (o.matchers.mask != matchers_.mask || o.matchers.temperature != matchers_.temperature) {
      matchers_ = MatcherHits{};
    }
  }
  if (o.endMs > lastEndMs_) lastEndMs_ = o.endMs;
  return report;
}

uint8_t PressGate::poll(uint64_t nowMs, bool quiet, uint32_t generation, const RuleRef* rules,
                        size_t ruleCount) {
  if (!quiet) return 0;
  if (open_ && nowMs >= lastEndMs_ + SILENCE_MS) close();
  if (!ready_) return 0;
  ready_ = false;  // used once, whatever happens below
  if (nowMs < readyAtMs_ || nowMs - readyAtMs_ > DECISION_MAX_AGE_MS) return 0;
  if (generation != readyGeneration_ || rules == nullptr) return 0;

  uint8_t chosen = 0;
  for (size_t i = 0; i < ruleCount; ++i) {
    const RuleRef& r = rules[i];
    if (!r.enabled || r.id == 0 || (chosen != 0 && r.id >= chosen)) continue;
    bool hit = false;
    if (r.trigger >= 1 && r.trigger <= EXACT_SLOTS) {
      hit = ((readyExact_ >> (r.trigger - 1u)) & 1u) != 0;
    } else if (r.trigger >= FIRST_MATCHER_SLOT && r.trigger < FIRST_MATCHER_SLOT + MATCHER_SLOTS) {
      hit = ((readyMatchers_ >> (r.trigger - FIRST_MATCHER_SLOT)) & 1u) != 0;
    }
    if (hit) chosen = r.id;
  }
  return chosen;
}

}  // namespace polyglot
