#include "polyglot/capture.h"

#include <string.h>

namespace polyglot {

namespace {

bool counterAgrees(uint32_t seen, uint32_t current, uint32_t previous, uint32_t modulus) {
  return seen % modulus == (current + modulus - previous) % modulus;
}

bool validId(const char* id) {
  if (id == nullptr) return false;
  for (size_t i = 0; i < EXPERIMENT_ID_LEN; ++i) {
    const char c = id[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return id[EXPERIMENT_ID_LEN] == '\0';
}

}  // namespace

void CaptureEngine::begin(uint64_t nowUs, bool capable, CaptureObserver* observer) {
  observer_ = observer;
  capable_ = capable;
  lastAuditUs_ = nowUs;
  lastEdgeUs_ = nowUs;
  // A line that is already low is a signal whose start was never seen.
  if (!source_.status().lineHigh) {
    startCapture(Edge{nowUs, false});
    truncated_ = true;
    latchLoss();
  }
}

void CaptureEngine::latchLoss() {
  loss_ = true;
  tainted_ = true;
  idle_ = false;
  ++lossEvents_;
}

void CaptureEngine::noteUnavailable() { latchLoss(); }

void CaptureEngine::checkDropped() {
  const uint32_t dropped = source_.status().dropped;
  if (dropped != droppedSeen_) {
    droppedSeen_ = dropped;
    latchLoss();
  }
}

void CaptureEngine::poll(uint64_t nowUs) {
  const bool auditExpired = capable_ &&
      (nowUs < lastAuditUs_ || nowUs - lastAuditUs_ > MAX_COUNTER_AUDIT_US);
  if (auditExpired) {
    latchLoss();
    lastAuditUs_ = nowUs;
  }
  checkDropped();  // before draining, so captures built from those edges are marked
  bool drained = false;
  for (size_t i = 0; i < MAX_EDGES_PER_POLL; ++i) {
    Edge edge;
    if (!source_.pop(edge)) {
      drained = true;
      break;
    }
    onEdge(edge);
  }
  checkDropped();
  if (!drained) {
    idle_ = false;
    return;
  }
  if (active_ && lineHigh_ && nowUs >= lastEdgeUs_ && nowUs - lastEdgeUs_ >= CAPTURE_IDLE_US) {
    complete();
  }
  if (active_) {
    idle_ = false;
  } else {
    audit(nowUs);
  }
}

void CaptureEngine::onEdge(const Edge& edge) {
  idle_ = false;
  if (active_ && lineHigh_ && edge.atUs >= lastEdgeUs_ &&
      edge.atUs - lastEdgeUs_ >= CAPTURE_IDLE_US) {
    complete();  // poll() was late; the boundary is still where the silence says it is
  }
  if (!active_) {
    startCapture(edge);
    return;
  }
  if (edge.atUs <= lastEdgeUs_ || edge.high == lineHigh_) {
    // Time went backwards, a zero duration, or two edges merged into one interrupt.
    truncated_ = true;
    latchLoss();
  } else {
    append(edge.atUs - lastEdgeUs_);
  }
  if (edge.atUs > lastEdgeUs_) lastEdgeUs_ = edge.atUs;
  lineHigh_ = edge.high;
}

void CaptureEngine::startCapture(const Edge& edge) {
  Capture& c = current();
  c.count = 0;
  active_ = true;
  idle_ = false;
  truncated_ = false;
  mismatch_ = false;
  // A capture can't start by going high, or before the previous edge.
  if (edge.high || edge.atUs < lastEdgeUs_) {
    truncated_ = true;
    latchLoss();
  }
  if (edge.atUs > lastEdgeUs_) lastEdgeUs_ = edge.atUs;
  c.startMs = lastEdgeUs_ / 1000;
  lineHigh_ = edge.high;
}

void CaptureEngine::append(uint64_t duration) {
  if (truncated_) return;
  Capture& c = current();
  if (duration > UINT32_MAX) {
    truncated_ = true;
    latchLoss();
  } else if (c.count >= MAX_TIMINGS) {
    truncated_ = true;
    // Outside an experiment the overflow flag is enough: the capture is never acted on.
    if (experiment_) latchLoss();
  } else {
    c.timings[c.count++] = static_cast<uint32_t>(duration);
  }
}

void CaptureEngine::complete() {
  Capture& c = current();
  active_ = false;
  c.endMs = lastEdgeUs_ / 1000;
  c.inExperiment = experiment_;
  c.seq = 0;
  if (experiment_) {
    if (seq_ == UINT32_MAX) {
      latchLoss();
      return;
    }
    // The number is used even if the capture can't be kept, so the gap stays visible.
    c.seq = ++seq_;
  }
  // Nothing representable. Whatever caused this has already latched a loss.
  if (c.count == 0) return;
  const bool retain = experiment_ || !observer_;
  if (retain && queued_ == CAPTURE_QUEUE) {
    latchLoss();
    return;
  }
  c.overflow = truncated_;
  c.captureLoss = tainted_ || (experiment_ && loss_);
  if (observer_) observer_->observeCapture(c);
  if (retain) ++queued_;
}

// Runs only between captures with the ring drained. The interrupt's edge count has to equal
// the hardware's, and the line has to be high. A mismatch must last AUDIT_SETTLE_US with no
// new edge before it counts as a loss, because an interrupt may just be pending.
void CaptureEngine::audit(uint64_t nowUs) {
  idle_ = false;
  const EdgeStatus s = source_.status();
  if (!s.stable) {
    mismatch_ = false;
    return;
  }
  bool countsAgree = true;
  if (capable_) {
    const uint32_t seen = s.seen - auditSeen_;
    countsAgree = s.hardwareValid &&
        counterAgrees(seen, s.hardware, auditHardware_, HARDWARE_COUNT_MODULUS) &&
        counterAgrees(seen, s.secondHardware, auditSecondHardware_, SECOND_COUNT_MODULUS);
  }
  if (countsAgree && s.lineHigh) {
    mismatch_ = false;
    tainted_ = false;
    auditSeen_ = s.seen;
    auditHardware_ = s.hardware;
    auditSecondHardware_ = s.secondHardware;
    lastAuditUs_ = nowUs;
    idle_ = true;
    return;
  }
  if (!mismatch_ || s.seen != mismatchSeen_) {
    mismatch_ = true;
    mismatchSeen_ = s.seen;
    mismatchSinceUs_ = nowUs;
    return;
  }
  if (nowUs < mismatchSinceUs_ || nowUs - mismatchSinceUs_ < AUDIT_SETTLE_US) return;

  mismatch_ = false;
  latchLoss();
  if (capable_ && !s.hardwareValid) {
    capable_ = false;  // the independent count is gone, so experiments stay refused
    return;
  }
  auditSeen_ = s.seen;
  auditHardware_ = s.hardware;
  auditSecondHardware_ = s.secondHardware;
  lastAuditUs_ = nowUs;
  if (!s.lineHigh) {
    // The falling edge was missed. Wait for this signal to end, but keep none of it.
    startCapture(Edge{nowUs, false});
    truncated_ = true;
  }
}

Fence CaptureEngine::snapshot(uint64_t nowUs) const {
  Fence f;
  f.seq = seq_;
  f.nowMs = nowUs / 1000;
  f.receiverIdle = idle_;
  f.captureLoss = loss_;
  return f;
}

Fence CaptureEngine::fence(uint64_t nowUs) {
  poll(nowUs);
  return snapshot(nowUs);
}

ExperimentResult CaptureEngine::startExperiment(const char* id, uint64_t nowUs, Fence& out) {
  if (!validId(id)) return ExperimentResult::BadId;
  poll(nowUs);
  if (!capable_ || seq_ == UINT32_MAX) return ExperimentResult::Unavailable;
  if (experiment_ || !idle_ || queued_ > 0) return ExperimentResult::Busy;
  memcpy(experimentId_, id, sizeof(experimentId_));
  experiment_ = true;
  loss_ = false;
  out = snapshot(nowUs);
  return ExperimentResult::Ok;
}

ExperimentResult CaptureEngine::stopExperiment(const char* id, uint64_t nowUs, Fence& out) {
  if (!experiment_ || !validId(id) || strcmp(id, experimentId_) != 0) {
    return ExperimentResult::BadId;
  }
  poll(nowUs);
  if (!idle_) return ExperimentResult::Pending;
  experiment_ = false;
  out = snapshot(nowUs);
  return ExperimentResult::Ok;
}

ExperimentResult CaptureEngine::abortExperiment(const char* id, uint64_t nowUs, Fence& out) {
  if (!experiment_ || !validId(id) || strcmp(id, experimentId_) != 0) {
    return ExperimentResult::BadId;
  }
  poll(nowUs);
  latchLoss();
  experiment_ = false;
  out = snapshot(nowUs);
  return ExperimentResult::Ok;
}

void CaptureEngine::popFront() {
  if (queued_ == 0) return;
  // current() is first_ + queued_, so a capture in progress keeps its slot.
  first_ = (first_ + 1) % SLOTS;
  --queued_;
}

bool CaptureEngine::pendingThrough(uint32_t seq) const {
  for (size_t i = 0; i < queued_; ++i) {
    const Capture& c = slots_[(first_ + i) % SLOTS];
    if (c.inExperiment && c.seq <= seq) return true;
  }
  return false;
}

}  // namespace polyglot
