#include "field/arm_gesture.h"

namespace drivelink::field {

const char* armStateName(ArmState s) {
  switch (s) {
    case ArmState::Lockout:            return "LOCKOUT";
    case ArmState::Idle:               return "IDLE";
    case ArmState::Holding:            return "HOLDING";
    case ArmState::ConfirmWaitRelease: return "CONFIRM_WAIT_RELEASE";
    case ArmState::Confirm:            return "CONFIRM";
    case ArmState::Armed:              return "ARMED";
  }
  return "?";
}

const char* armActionName(ArmAction a) {
  switch (a) {
    case ArmAction::None:           return "NONE";
    case ArmAction::ShowConfirm:    return "ARM_REQUEST";
    case ArmAction::Arm:            return "ARM_CONFIRMED_PRG";
    case ArmAction::ConfirmTimeout: return "ARM_REQUEST_TIMEOUT";
    case ArmAction::ConfirmCancel:  return "ARM_REQUEST_CANCELLED";
    case ArmAction::DisarmHold:     return "DISARM_PRG";
    case ArmAction::DisarmTimeout:  return "DISARM_SESSION_TIMEOUT";
    case ArmAction::Mark:           return "MARK";
  }
  return "?";
}

ArmAction ArmGesture::update(bool pressedRaw, uint32_t now) {
  // Debounce: a level counts once it has been stable for debounceMs.
  if (pressedRaw != raw_) {
    raw_ = pressedRaw;
    rawSinceMs_ = now;
  }
  bool pressEdge = false;
  bool releaseEdge = false;
  if (raw_ != stable_ && now - rawSinceMs_ >= cfg_.debounceMs) {
    stable_ = raw_;
    pressEdge = stable_;
    releaseEdge = !stable_;
    if (pressEdge) pressedAtMs_ = now;
  }
  if (!stable_) needRelease_ = false;

  switch (state_) {
    case ArmState::Lockout:
      if (now >= cfg_.lockoutMs && !stable_) state_ = ArmState::Idle;
      return ArmAction::None;

    case ArmState::Idle:
      if (pressEdge && !needRelease_) state_ = ArmState::Holding;
      return ArmAction::None;

    case ArmState::Holding:
      if (!stable_) {
        state_ = ArmState::Idle;
        return ArmAction::None;
      }
      if (now - pressedAtMs_ >= cfg_.holdMs) {
        state_ = ArmState::ConfirmWaitRelease;
        deadlineMs_ = now + cfg_.confirmMs;
        return ArmAction::ShowConfirm;
      }
      return ArmAction::None;

    case ArmState::ConfirmWaitRelease:
      if (reached(now, deadlineMs_)) {
        state_ = ArmState::Idle;
        needRelease_ = stable_;
        return ArmAction::ConfirmTimeout;
      }
      if (releaseEdge) state_ = ArmState::Confirm;
      return ArmAction::None;

    case ArmState::Confirm:
      if (reached(now, deadlineMs_)) {
        state_ = ArmState::Idle;
        needRelease_ = stable_;
        return ArmAction::ConfirmTimeout;
      }
      if (releaseEdge) {
        if (now - pressedAtMs_ < cfg_.clickMaxMs) {
          state_ = ArmState::Armed;
          local_ = true;
          deadlineMs_ = now + cfg_.sessionMs;
          return ArmAction::Arm;
        }
        state_ = ArmState::Idle;      // pressed too long to be a click: cancel
        return ArmAction::ConfirmCancel;
      }
      return ArmAction::None;

    case ArmState::Armed:
      if (local_ && reached(now, deadlineMs_)) {
        state_ = ArmState::Idle;
        local_ = false;
        needRelease_ = stable_;
        return ArmAction::DisarmTimeout;
      }
      if (stable_ && now - pressedAtMs_ >= cfg_.disarmHoldMs) {
        state_ = ArmState::Idle;
        local_ = false;
        needRelease_ = true;
        return ArmAction::DisarmHold;
      }
      if (releaseEdge && now - pressedAtMs_ < cfg_.clickMaxMs) return ArmAction::Mark;
      return ArmAction::None;
  }
  return ArmAction::None;
}

void ArmGesture::externalArm(uint32_t) {
  state_ = ArmState::Armed;
  local_ = false;
  needRelease_ = stable_;
}

void ArmGesture::externalDisarm() {
  if (state_ == ArmState::Armed || state_ == ArmState::Confirm || state_ == ArmState::ConfirmWaitRelease ||
      state_ == ArmState::Holding) {
    state_ = ArmState::Idle;
  }
  local_ = false;
  needRelease_ = stable_;
}

uint32_t ArmGesture::sessionRemainingMs(uint32_t now) const {
  if (!localSession() || reached(now, deadlineMs_)) return 0;
  return deadlineMs_ - now;
}

uint32_t ArmGesture::confirmRemainingMs(uint32_t now) const {
  if ((state_ != ArmState::Confirm && state_ != ArmState::ConfirmWaitRelease) || reached(now, deadlineMs_)) return 0;
  return deadlineMs_ - now;
}

}  // namespace drivelink::field
