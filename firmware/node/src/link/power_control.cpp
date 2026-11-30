#include "power_control.h"

#include <math.h>

namespace drivelink::link {

const char* apcActionName(ApcAction a) {
  switch (a) {
    case ApcAction::Hold:         return "HOLD";
    case ApcAction::Decrease:     return "DECREASE";
    case ApcAction::Increase:     return "INCREASE";
    case ApcAction::StepUpOnLoss: return "STEP_UP_ON_LOSS";
    case ApcAction::ResetToMax:   return "RESET_TO_MAX";
  }
  return "?";
}

PowerControl::PowerControl(const ApcConfig& config) : cfg_(config), current_(0) {
  current_ = clamp(cfg_.initialDbm);
}

int8_t PowerControl::clamp(int v) const {
  if (v > cfg_.maxDbm) return cfg_.maxDbm;
  if (v < cfg_.minDbm) return cfg_.minDbm;
  return static_cast<int8_t>(v);
}

ApcAction PowerControl::setPower(int v, ApcAction reason) {
  const int8_t next = clamp(v);
  if (next == current_) {
    lastAction_ = ApcAction::Hold;
  } else {
    current_ = next;
    adjustments_++;
    lastAction_ = reason;
  }
  return lastAction_;
}

float PowerControl::marginDb(float rssiDbm, float snrDb) const {
  const float snrMargin = snrDb - cfg_.snrRequiredDb;
  const float rssiMargin = rssiDbm - cfg_.sensitivityDbm;
  return snrMargin < rssiMargin ? snrMargin : rssiMargin;
}

ApcAction PowerControl::onCycle(const ApcCycleInput& in) {
  if (in.anyMissed) {
    consecutiveMisses_++;
    if (consecutiveMisses_ >= cfg_.missesBeforeStepUp) {
      consecutiveMisses_ = 0;
      return setPower(current_ + cfg_.maxStepDb, ApcAction::StepUpOnLoss);
    }
    lastAction_ = ApcAction::Hold;  // never reduce while a peer is missing
    return lastAction_;
  }
  consecutiveMisses_ = 0;

  if (!in.anyReport) {  // nobody expected, nobody answered: nothing to adapt to
    lastAction_ = ApcAction::Hold;
    return lastAction_;
  }

  // The report describes the power the ping was SENT with, which may differ from current_.
  const float excess = in.worstMarginDb - cfg_.targetMarginDb;
  if (excess > cfg_.hysteresisDb) {
    int step = static_cast<int>(floorf(excess));
    if (step > cfg_.maxStepDb) step = cfg_.maxStepDb;
    return setPower(in.powerUsedDbm - step, ApcAction::Decrease);
  }
  if (excess < -cfg_.hysteresisDb) {
    int step = static_cast<int>(ceilf(-excess));
    if (step > cfg_.maxStepDb) step = cfg_.maxStepDb;
    return setPower(in.powerUsedDbm + step, ApcAction::Increase);
  }
  lastAction_ = ApcAction::Hold;
  return lastAction_;
}

ApcAction PowerControl::onLinkLost() {
  consecutiveMisses_ = 0;
  return setPower(cfg_.maxDbm, ApcAction::ResetToMax);
}

}  // namespace drivelink::link
