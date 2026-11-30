// Adaptive Power Control (APC): closed-loop transmit power, driven by how well PEERS
// receive OUR transmissions (their RSSI/SNR reports in PONG), not by how well we hear them.
// Pure C++.
//
// Once per ping cycle:
//   - every expected peer answered: steer the WEAKEST peer's link margin toward the
//     target. Reduce power if it's above target + hysteresis, raise it if below
//     target - hysteresis. Steps are bounded by maxStepDb.
//   - some expected peer did not answer: never reduce. After `missesBeforeStepUp`
//     consecutive such cycles, step up by maxStepDb.
//   - link lost (no peer connected any more): jump to maxDbm, to re-acquire.
// Output is always clamped to [minDbm, maxDbm]. It is conducted power at the radio, not ERP.
#pragma once

#include <stdint.h>

namespace drivelink::link {

struct ApcConfig {
  int8_t minDbm;
  int8_t maxDbm;
  int8_t initialDbm;
  float targetMarginDb;
  float hysteresisDb;
  int8_t maxStepDb;
  float snrRequiredDb;
  float sensitivityDbm;
  uint8_t missesBeforeStepUp;
};

struct ApcCycleInput {
  bool anyReport = false;       // did at least one peer report?
  float worstMarginDb = 0.0f;   // minimum margin over all reports (valid if anyReport)
  bool anyMissed = false;       // did any expected peer fail to answer?
  int8_t powerUsedDbm = 0;      // power the PING of this cycle was sent with
};

enum class ApcAction : uint8_t { Hold, Decrease, Increase, StepUpOnLoss, ResetToMax };
const char* apcActionName(ApcAction a);

class PowerControl {
 public:
  explicit PowerControl(const ApcConfig& config);

  int8_t currentDbm() const { return current_; }
  const ApcConfig& config() const { return cfg_; }

  // Link margin of one received transmission, from the receiver's RSSI and SNR.
  float marginDb(float rssiDbm, float snrDb) const;

  ApcAction onCycle(const ApcCycleInput& in);
  ApcAction onLinkLost();

  ApcAction lastAction() const { return lastAction_; }
  uint32_t adjustments() const { return adjustments_; }

 private:
  int8_t clamp(int v) const;
  ApcAction setPower(int v, ApcAction reason);

  ApcConfig cfg_;
  int8_t current_;
  uint8_t consecutiveMisses_ = 0;
  ApcAction lastAction_ = ApcAction::Hold;
  uint32_t adjustments_ = 0;
};

}  // namespace drivelink::link
