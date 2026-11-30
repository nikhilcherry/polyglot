// Nonblocking, single-loop A/B light control. No hardware dependency.
#pragma once
#include "link/link_manager.h"

namespace polyglot {
using LightMessage = drivelink::protocol::lights::Message;

enum class LightStage { Idle, Heard, Sent, Delivered, Received, Acting, Confirmed, Failed, Unknown };
struct LightProgress {
  LightStage stage = LightStage::Idle;
  LightMessage message;
  uint16_t stages = 0; // stages observed for this ID (used for OLED history)
  const char* error = nullptr; // USB v1 error code if applicable
};
const char* stageName(LightStage stage);

enum class SavePoll { Pending, Verified, Error };
enum class BulbPoll { Pending, AllConfirmed, Unconfirmed };

// Called from the radio loop. Read cached readiness, reserve IDs only from an
// already-verified block, enqueue work on start and poll it on subsequent ticks.
// Never re-enter Automation from progress(). Each start/poll pair is ID-bound.
class LightServices {
 public:
  virtual ~LightServices() = default;
  virtual bool storageHealthy() const = 0;
  // Remains true during normal active work. Latch lost connectivity for the
  // current transaction even if Wi-Fi recovers before the next poll.
  virtual bool bulbsReady() const = 0;
  virtual bool nextId(uint64_t& id) = 0;
  // Serialize writes, reject if a previous worker is still running, and never
  // decrease the durable counter. A timed-out save may finish but cannot act.
  virtual bool startSave(uint64_t id) = 0;
  virtual SavePoll pollSave(uint64_t id) = 0; // Verified only after durable readback
  virtual bool startBulbs(uint64_t id, bool on, uint32_t now) = 0; // false = no action started
  virtual BulbPoll pollBulbs(uint64_t id, uint32_t now) = 0;
  virtual void stopBulbs(uint64_t id) = 0; // invalidate work; no later sets or completions
  virtual void progress(const LightProgress& event) = 0;
};

class Automation final : private drivelink::link::LightListener {
 public:
  Automation(drivelink::link::LinkManager& link, LightServices& services)
    : link_(link), services_(services) {}
  // Once per boot. Values are the verified installation epoch and B high-water
  // counter. Normal boot with absent/unhealthy state must pass epoch zero.
  void begin(uint32_t now, uint32_t epoch, uint32_t highWater);
  // nullptr = admitted; id is available before the first progress callback.
  // Failures return a fixed USB error. Rule zero selects a manual run.
  const char* submit(uint8_t action, uint8_t rule, uint32_t now, uint64_t& id);
  void tick(uint32_t now);
  bool busy() const;
  const LightProgress& last() const { return last_; }

 private:
  enum class Phase { Idle, AwaitResult, AwaitAckTx, StartSave, Saving, StartLocal, Bulbs };
  struct Outcome { LightMessage fire; uint32_t savedAt = 0; };
  bool onFire(const LightMessage& m, uint32_t now, uint32_t receiptUncertaintyMs) override;
  void onResult(const LightMessage& m, uint32_t now) override;
  void onFireStarted(uint16_t h, uint16_t seq, uint32_t now) override;
  void onFireDelivered(uint16_t h, uint32_t now) override;
  void onFireDropped(uint16_t h, uint32_t now) override;
  void onFireAckDone(uint64_t id, uint16_t seq, uint32_t now, uint32_t txStartedMs) override;

  void announce(LightStage stage, const LightMessage& m, const char* error = nullptr);
  void emitHeard();
  bool warm(uint32_t now, uint32_t uncertaintyMs = 0);
  void remember(LightMessage m, uint8_t status, uint32_t now);
  void finishB(uint8_t status, uint32_t now);
  void report(const LightMessage& m);
  void startBulbs(uint32_t now);

  drivelink::link::LinkManager& link_;
  LightServices& services_;
  char role_ = '?';
  uint32_t boot_ = 0, epoch_ = 0, seen_ = 0, durable_ = 0;
  bool warmed_ = false, heardPending_ = false, sent_ = false;
  uint16_t handle_ = 0;
  uint32_t since_ = 0, ackDoneAt_ = 0;
  Phase phase_ = Phase::Idle;
  LightMessage current_;
  LightProgress last_;
  // At this modulation fewer than 32 distinct FIREs can be received within
  // their 2 s retry horizon. Eviction still leaves the RAM high-water guard.
  Outcome outcomes_[32]{};
  unsigned nextOutcome_ = 0;
};
} // namespace polyglot
