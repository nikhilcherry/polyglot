// Local arming gesture for the PRG button (standalone field runs). Pure C++: the caller samples
// the pin and passes the time, so every rule is host-tested.
//
//   LOCKOUT  boot .. LOCKOUT_MS, and until the button has been seen released. A button held at
//            power-up (which also selects the ESP32 download mode) never counts.
//   IDLE     silent. Press starts HOLDING.
//   HOLDING  released early -> IDLE (nothing happens). Held HOLD_MS -> ShowConfirm.
//   CONFIRM_WAIT_RELEASE -> CONFIRM: the user must let go, then CLICK (press shorter than
//            CLICK_MAX_MS) within CONFIRM_MS -> Arm. Timeout or a long press -> cancel.
//   ARMED    local session ends after SESSION_MS (DisarmTimeout) or by holding DISARM_HOLD_MS
//            (DisarmHold). A short click only records a checkpoint mark. Nothing else changes state.
// A serial /arm puts the machine in ARMED without a session timer; /disarm returns it to IDLE.
#pragma once

#include <stdint.h>

namespace drivelink::field {

struct ArmGestureConfig {
  uint32_t lockoutMs;
  uint32_t holdMs;
  uint32_t confirmMs;
  uint32_t sessionMs;
  uint32_t disarmHoldMs;
  uint32_t clickMaxMs;
  uint32_t debounceMs;
};

enum class ArmState : uint8_t { Lockout, Idle, Holding, ConfirmWaitRelease, Confirm, Armed };
const char* armStateName(ArmState s);

enum class ArmAction : uint8_t {
  None,
  ShowConfirm,     // the hold was long enough: show "ARM? click = YES"
  Arm,             // confirmed: open the gate
  ConfirmTimeout,  // nobody clicked
  ConfirmCancel,   // long press instead of a click
  DisarmHold,      // user held the button while armed: close the gate
  DisarmTimeout,   // local session expired: close the gate
  Mark,            // short click while armed: record a checkpoint, no radio action
};
const char* armActionName(ArmAction a);

class ArmGesture {
 public:
  explicit ArmGesture(const ArmGestureConfig& cfg) : cfg_(cfg) {}

  ArmAction update(bool pressedRaw, uint32_t nowMs);
  void externalArm(uint32_t nowMs);  // serial /arm
  void externalDisarm();             // serial /disarm

  ArmState state() const { return state_; }
  bool localSession() const { return state_ == ArmState::Armed && local_; }
  // Milliseconds left of the local session / of the confirm window; 0 if not applicable.
  uint32_t sessionRemainingMs(uint32_t nowMs) const;
  uint32_t confirmRemainingMs(uint32_t nowMs) const;
  bool buttonDown() const { return stable_; }

 private:
  static bool reached(uint32_t now, uint32_t t) { return static_cast<int32_t>(now - t) >= 0; }

  ArmGestureConfig cfg_;
  ArmState state_ = ArmState::Lockout;
  bool raw_ = false;
  bool stable_ = false;
  uint32_t rawSinceMs_ = 0;
  uint32_t pressedAtMs_ = 0;
  uint32_t deadlineMs_ = 0;
  bool needRelease_ = false;
  bool local_ = false;
};

}  // namespace drivelink::field
