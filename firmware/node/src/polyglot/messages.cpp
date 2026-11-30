#include "polyglot/messages.h"
#include "transport/lora_modulation.h"

namespace polyglot {
namespace {
namespace wire = drivelink::protocol::lights;
using namespace drivelink;
constexpr uint32_t WAIT_MS = 7000, ACK_MS = 150, SAVE_MS = 250, BULB_MS = 2000;
constexpr auto modulation = transport::CONFIGURED_MODULATION;
constexpr auto fireAir = transport::loraAirtimeUs(modulation, protocol::PACKET_OVERHEAD + wire::FIRE_LEN);
constexpr uint32_t ackAirMs = transport::loraAirtimeUs(
    modulation, protocol::PACKET_OVERHEAD + protocol::ACK_PAYLOAD_SIZE) / 1000;
constexpr auto resultAir = transport::loraAirtimeUs(modulation, protocol::PACKET_OVERHEAD + wire::RESULT_LEN);
static_assert(fireAir == 71936 && resultAir == 71936);
constexpr auto alertMs = link_config::CLASS_POLICY[static_cast<size_t>(link::TxClass::Alert)].ttlMs;
static_assert(2 * alertMs + (fireAir + resultAir + 1998)/1000 + ACK_MS + SAVE_MS + BULB_MS < WAIT_MS);
constexpr uint32_t CACHE_MS = alertMs + (fireAir + radio_config::TX_OVERHEAD_ALLOWANCE_US + 999)/1000 + 100;

#ifdef POLYGLOT_ONE_NODE
constexpr bool local = true;
#else
constexpr bool local = false;
#endif

bool sameFire(const LightMessage& a, const LightMessage& b) {
  return a.id == b.id && a.seq == b.seq && a.rule == b.rule &&
         a.action == b.action && a.stamp == b.stamp;
}
} // namespace

const char* stageName(LightStage stage) {
  switch (stage) {
    case LightStage::Idle: return "idle";
    case LightStage::Heard: return "heard";
    case LightStage::Sent: return "sent";
    case LightStage::Delivered: return "delivered";
    case LightStage::Received: return "received";
    case LightStage::Acting: return "acting";
    case LightStage::Confirmed: return "confirmed";
    case LightStage::Failed: return "failed";
    case LightStage::Unknown: return "unknown";
  }
  return "unknown";
}

void Automation::begin(uint32_t now, uint32_t epoch, uint32_t highWater) {
  role_ = drivelink::node_roles::roleFor(link_.nodeId());
  if (!link_.nodeId() || link_.nodeId() != wire::enrolled(role_)) role_ = '?';
  boot_ = now;
  epoch_ = epoch;
  seen_ = durable_ = highWater;
  link_.listenLights(local ? nullptr : this);
}

bool Automation::warm(uint32_t now, uint32_t uncertaintyMs) {
  if (warmed_) return true;
  const uint32_t age = now - boot_;
  // Once even the oldest admissible FIRE is clear of quarantine, retain
  // that fact across future millis() wraparounds.
  if (age >= WAIT_MS + ACK_MS) warmed_ = true;
  return age >= WAIT_MS + uncertaintyMs;
}

bool Automation::busy() const {
  return phase_ != Phase::Idle || (handle_ && link_.lightsOutstanding(handle_));
}

const char* Automation::submit(uint8_t action, uint8_t rule, uint32_t now, uint64_t& id) {
  id = 0;
  if (!wire::validAction(action) || rule > 32) return "bad_request";
  if (role_ != 'A' || !warm(now)) return "unavailable";
  if (!epoch_ || !services_.storageHealthy()) return "store_error";
  if (busy()) return "busy";
  if (local && !services_.bulbsReady()) return "unavailable";
  uint64_t allocated = 0;
  if (!services_.nextId(allocated) || (allocated >> 32) != epoch_ ||
      static_cast<uint32_t>(allocated) <= seen_) return "store_error";
  seen_ = static_cast<uint32_t>(allocated);
  current_ = {allocated, rule, action};
  handle_ = local ? 0 : link_.sendLights(current_, true, now);
  if (!local && !handle_) return "full";
  id = allocated;
  heardPending_ = true;
  sent_ = false;
  phase_ = local ? Phase::StartLocal : Phase::AwaitResult;
  since_ = now;
  return nullptr;
}

void Automation::announce(LightStage stage, const LightMessage& m, const char* error) {
  const auto history = last_.message.id == m.id ? last_.stages : 0;
  last_ = {stage, m, static_cast<uint16_t>(history | (1u << static_cast<unsigned>(stage))), error};
  services_.progress(last_);
}

void Automation::emitHeard() {
  if (!heardPending_) return;
  heardPending_ = false;
  announce(LightStage::Heard, current_);
}

void Automation::report(const LightMessage& m) {
  switch (m.status) {
    case wire::Confirmed: announce(LightStage::Confirmed, m); break;
    case wire::BadRequest: announce(LightStage::Failed, m, "bad_request"); break;
    case wire::Busy: announce(LightStage::Failed, m, "busy"); break;
    case wire::Unavailable: announce(LightStage::Failed, m, "unavailable"); break;
    case wire::StorageError: announce(LightStage::Failed, m, "store_error"); break;
    default: announce(LightStage::Unknown, m, "unknown_result"); break;
  }
}

void Automation::onFireStarted(uint16_t h, uint16_t seq, uint32_t) {
  if (phase_ != Phase::AwaitResult || h != handle_) return;
  emitHeard();
  sent_ = true;
  current_.seq = seq;
  announce(LightStage::Sent, current_);
}

void Automation::onFireDelivered(uint16_t h, uint32_t now) {
  if (phase_ != Phase::AwaitResult || h != handle_) return;
  if (now - since_ < WAIT_MS) announce(LightStage::Delivered, current_);
}

void Automation::onFireDropped(uint16_t h, uint32_t) {
  if (phase_ != Phase::AwaitResult || h != handle_) return;
  handle_ = 0;
  // A peer may have acted even when all its ACKs were lost. Continue accepting
  // a matching RESULT through the original end-to-end deadline.
  if (sent_) return;
  emitHeard();
  phase_ = Phase::Idle;
  announce(LightStage::Failed, current_, "unavailable");
}

void Automation::onResult(const LightMessage& m, uint32_t now) {
  if (phase_ != Phase::AwaitResult || !sent_ || now - since_ >= WAIT_MS ||
      m.id != current_.id || m.rule != current_.rule || m.seq != current_.seq) return;
  if (handle_) link_.cancelLights(handle_);
  phase_ = Phase::Idle;
  current_.status = m.status;
  report(current_);
}

void Automation::remember(LightMessage m, uint8_t status, uint32_t now) {
  m.status = status;
  outcomes_[nextOutcome_] = {m, now};
  nextOutcome_ = (nextOutcome_ + 1) % 32;
  link_.sendLights(m, false, now);
}

bool Automation::onFire(const LightMessage& m, uint32_t now, uint32_t receiptUncertaintyMs) {
  if (local || role_ != 'B' || !epoch_ || (m.id >> 32) != epoch_) return false;
  if (phase_ != Phase::Idle && m.id == current_.id) return sameFire(current_, m);
  for (const auto& cached : outcomes_) {
    if (cached.fire.id != m.id || now - cached.savedAt >= CACHE_MS) continue;
    if (!sameFire(cached.fire, m)) return false;
    link_.sendLights(cached.fire, false, now);
    return true;
  }
  uint32_t counter = static_cast<uint32_t>(m.id);
  if (counter <= seen_ || counter <= durable_ || counter - durable_ > 65536) return false;
  seen_ = counter; // includes terminal rejections; a later retry must never act
  uint8_t error = 0;
  if (!services_.storageHealthy()) error = wire::StorageError;
  else if (phase_ != Phase::Idle) error = wire::Busy;
  else if (receiptUncertaintyMs >= ACK_MS || !warm(now, receiptUncertaintyMs) ||
           !services_.bulbsReady()) error = wire::Unavailable;
  if (error) {
    remember(m, error, now);
    if (phase_ == Phase::Idle) {
      auto failed = m;
      failed.status = error;
      report(failed);
    }
    return true;
  }
  current_ = m;
  phase_ = Phase::AwaitAckTx;
  since_ = now - receiptUncertaintyMs;
  announce(LightStage::Received, m);
  return true;
}

void Automation::onFireAckDone(uint64_t id, uint16_t seq, uint32_t now, uint32_t txStartedMs) {
  if (phase_ != Phase::AwaitAckTx || id != current_.id || seq != current_.seq ||
      now - since_ >= ACK_MS || now - txStartedMs < ackAirMs) return;
  // TX_DONE is required to enter StartSave. It can be polled long after the
  // interrupt. Start the save budget at the earliest possible ACK completion.
  ackDoneAt_ = txStartedMs + ackAirMs;
  phase_ = Phase::StartSave;
}

void Automation::finishB(uint8_t status, uint32_t now) {
  current_.status = status;
  phase_ = Phase::Idle;
  if (!local) remember(current_, status, now);
  report(current_);
}

void Automation::startBulbs(uint32_t now) {
  if (!services_.startBulbs(current_.id, current_.action == 240, now)) {
    finishB(wire::Unavailable, now);
    return;
  }
  since_ = now;
  phase_ = Phase::Bulbs;
  announce(LightStage::Acting, current_);
}

void Automation::tick(uint32_t now) {
  warm(now);
  emitHeard();
  if (handle_ && !link_.lightsOutstanding(handle_)) handle_ = 0;
  switch (phase_) {
    case Phase::Idle:
      return;
    case Phase::AwaitResult:
      if (now - since_ < WAIT_MS && services_.storageHealthy()) return;
      if (handle_) link_.cancelLights(handle_);
      phase_ = Phase::Idle;
      announce(sent_ ? LightStage::Unknown : LightStage::Failed, current_, sent_ ? "unknown_result" : (services_.storageHealthy() ? "timeout" : "store_error"));
      return;
    case Phase::Bulbs: {
      auto done = BulbPoll::Unconfirmed;
      if (now - since_ < BULB_MS && services_.storageHealthy() && services_.bulbsReady())
        done = services_.pollBulbs(current_.id, now);
      if (done == BulbPoll::Pending) return;
      services_.stopBulbs(current_.id);
      finishB(done == BulbPoll::AllConfirmed ? wire::Confirmed : wire::Unconfirmed, now);
      return;
    }
    default: break;
  }

  // A reservation never waits for a reconnect, a delayed ACK, or a late save.
  if (!services_.storageHealthy()) { finishB(wire::StorageError, now); return; }
  if (!services_.bulbsReady()) { finishB(wire::Unavailable, now); return; }
  if (phase_ == Phase::StartLocal) {
    if (now - since_ >= ACK_MS) finishB(wire::Unavailable, now);
    else startBulbs(now);
    return;
  }
  if ((phase_ == Phase::AwaitAckTx || phase_ == Phase::StartSave) && now - since_ >= ACK_MS) {
    finishB(wire::Unavailable, now);
    return;
  }
  if (phase_ == Phase::AwaitAckTx) return;
  if (now - ackDoneAt_ >= SAVE_MS) { finishB(wire::StorageError, now); return; }
  if (phase_ == Phase::StartSave) {
    if (!services_.startSave(current_.id)) { finishB(wire::StorageError, now); return; }
    phase_ = Phase::Saving;
    return;
  }
  auto save = services_.pollSave(current_.id);
  if (save == SavePoll::Pending) return;
  if (save == SavePoll::Error) { finishB(wire::StorageError, now); return; }
  durable_ = static_cast<uint32_t>(current_.id);
  startBulbs(now);
}
} // namespace polyglot
