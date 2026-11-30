#include "field/field_tracker.h"

#include "config/field_config.h"

namespace drivelink::field {

namespace fc = field_config;

void SeqTracker::onAccepted(uint16_t seq) {
  received_++;
  if (!started_) {
    started_ = true;
    highest_ = seq;
    return;
  }
  const uint16_t ahead = static_cast<uint16_t>(seq - highest_);  // wrap-aware distance
  if (ahead == 0) return;
  const uint16_t back = static_cast<uint16_t>(highest_ - seq);
  if (ahead <= restartJump_) {
    missing_ += ahead - 1u;
    highest_ = seq;
  } else if (back <= restartJump_) {
    // Behind the newest: a frame we had counted as missing arrived late.
    if (missing_ > 0) missing_--;
  } else {
    // Far from the newest in both directions: the peer rebooted and picked a new random start.
    restarts_++;
    highest_ = seq;
  }
}

float SeqTracker::deliveryPercent() const {
  const uint32_t e = expected();
  return e == 0 ? 0.0f : 100.0f * static_cast<float>(received_) / static_cast<float>(e);
}

void ConnectionTracker::update(bool connected, uint32_t nowMs) {
  if (connected) {
    if (inOutage_) {
      const uint32_t dur = nowMs - outageStartMs_;
      outageTotalMs_ += dur;
      if (dur > outageLongestMs_) outageLongestMs_ = dur;
      reconnects_++;
      inOutage_ = false;
    }
    everConnected_ = true;
  } else if (everConnected_ && !inOutage_) {
    inOutage_ = true;
    outageStartMs_ = nowMs;
    lossEvents_++;
  }
}

uint32_t ConnectionTracker::currentOutageMs(uint32_t nowMs) const {
  return inOutage_ ? nowMs - outageStartMs_ : 0;
}

const char* qualityName(Quality q) {
  switch (q) {
    case Quality::None:      return "NONE";
    case Quality::Poor:      return "POOR";
    case Quality::Marginal:  return "MARGINAL";
    case Quality::Good:      return "GOOD";
    case Quality::Excellent: return "EXCELLENT";
  }
  return "?";
}

Quality estimateQuality(const QualityInput& in) {
  if (!in.connected || (!in.hasMargin && !in.hasPdr)) return Quality::None;
  Quality byMargin = Quality::Excellent;
  if (in.hasMargin) {
    if (in.marginDb < fc::QUALITY_MARGINAL_MARGIN_DB) byMargin = Quality::Poor;
    else if (in.marginDb < fc::QUALITY_GOOD_MARGIN_DB) byMargin = Quality::Marginal;
    else if (in.marginDb < fc::QUALITY_EXCELLENT_MARGIN_DB) byMargin = Quality::Good;
  }
  Quality byPdr = Quality::Excellent;
  if (in.hasPdr) {
    if (in.pdrPercent < fc::QUALITY_MARGINAL_PDR) byPdr = Quality::Poor;
    else if (in.pdrPercent < fc::QUALITY_GOOD_PDR) byPdr = Quality::Marginal;
    else if (in.pdrPercent < fc::QUALITY_EXCELLENT_PDR) byPdr = Quality::Good;
  }
  return byMargin < byPdr ? byMargin : byPdr;
}

}  // namespace drivelink::field
