// Medium access control: listen-before-talk with random backoff, priority scheduling and
// stop-and-wait ARQ for frames that request an ACK. Pure C++: time and randomness are
// injected, the medium is any transport::Transport, and nothing here blocks.
//
// State machine (one frame at a time, advanced by tick()):
//
//   IDLE --pick best ready frame--> BACKOFF --slots elapsed, duty OK--> CHANNEL_CHECK
//     ^                               ^  |                                  |
//     |                               |  +--better class ready: put back----+--> IDLE
//     |                               +------ busy / error: CW *= 2 ---------+
//     |                                                                     | free
//     +---- done (unreliable) / AWAITING_ACK (reliable) <-- TRANSMITTING <--+
//
// Rules:
//  * Random initial backoff of [0, CW) slots for every attempt (CW_MIN; ACKs CW_CONTROL),
//    so two nodes that become ready together rarely check the channel in the same slot.
//  * A free channel check is not proof of a free channel: two nodes can still pick the
//    same slot, or one may miss the other's preamble. Lost frames are recovered by ARQ,
//    and collisions are counted rather than assumed away.
//  * Hold rules: no frame starts if a better-class frame will be ready before it could
//    finish (bounds priority inversion to one frame on air); while a reliable frame waits
//    for its ACK, only CONTROL frames (ACKs) may be sent, so we never talk over the ACK.
//  * The duty-cycle limiter is consulted before every channel check and charged when a
//    transmission starts (conservative: failed transmissions are charged too).
//  * Sequence numbers are consumed when a frame is first handed to the medium. Retries re-send
//    the identical bytes (same seq and timestamp), so receivers can suppress duplicates.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "config/link_config.h"
#include "link/duty_cycle.h"
#include "link/power_control.h"
#include "link/tx_queue.h"
#include "protocol/codec.h"
#include "transport/transport.h"

namespace drivelink::link {

struct MacConfig {
  uint32_t nodeId;
  uint32_t slotMs;
  uint8_t cwMinSlots;
  uint8_t cwMaxSlots;
  uint8_t cwControlSlots;
  uint32_t ackTimeoutMs;
  uint32_t retryBackoffMinMs;
  uint32_t retryBackoffMaxMs;
  uint32_t dutyRecheckMs;
  const link_config::ClassPolicy* policy;  // TX_CLASS_COUNT entries, indexed by TxClass
};

// MacConfig with the values from link_config.h.
MacConfig defaultMacConfig(uint32_t nodeId);

enum class MacState : uint8_t { Idle, Backoff, ChannelCheck, Transmitting };
const char* macStateName(MacState s);

struct MacStats {
  uint32_t enqueued = 0;
  uint32_t rejectedFull = 0;
  uint32_t evicted = 0;
  uint32_t superseded = 0;
  uint32_t channelChecks = 0;
  uint32_t channelBusy = 0;        // checks that found the channel busy
  uint32_t channelErrors = 0;      // failed checks (treated as busy)
  uint32_t dutyDeferrals = 0;      // attempts postponed by the duty-cycle limiter
  uint32_t holdsForBetter = 0;     // a frame waited for a better class about to be ready
  uint32_t holdsForAck = 0;        // a frame waited because we expect an ACK
  uint32_t preempted = 0;          // a frame in backoff gave way to a better class
  uint32_t txStarted = 0;          // transmissions handed to the medium (all attempts)
  uint32_t txFirstAttempts = 0;
  uint32_t retransmissions = 0;
  uint32_t txFailed = 0;           // transport reported failure (incl. timeout)
  uint32_t txBlockedByGate = 0;
  uint32_t ackTimeouts = 0;
  uint32_t acksMatched = 0;
  uint32_t acksUnmatched = 0;      // late duplicate ACKs, or ACKs for unknown seqs
  uint32_t delivered = 0;          // reliable frames confirmed by ACK
  uint32_t retriesExhausted = 0;
  uint32_t expiredByClass[TX_CLASS_COUNT] = {};
  uint64_t airtimeChargedUs = 0;   // as charged to the duty-cycle limiter
};

class MacListener {
 public:
  virtual ~MacListener() = default;
  virtual void onStarted(const TxEntry&, uint32_t) {}
  virtual void onAckMatched(const TxEntry&, uint32_t) {}
  // After every completed transmission (e.attempts tells first vs retry).
  virtual void onTransmitted(const TxEntry& e, uint32_t nowMs) = 0;
  // A reliable frame was acknowledged.
  virtual void onDelivered(const TxEntry& e, uint32_t nowMs) = 0;
  // A frame left the queue without being delivered (or, if unreliable, transmitted).
  virtual void onDropped(const TxEntry& e, DropReason reason, uint32_t nowMs) = 0;
};

class Mac {
 public:
  using RandomFn = uint32_t (*)();

  Mac(const MacConfig& config, transport::Transport& transport, DutyCycleLimiter& duty,
      PowerControl& apc, RandomFn random, MacListener& listener);

  void begin(uint16_t initialSeq) { seq_ = initialSeq; }

  // Queues a frame. Type, flags and payload come from `packet`; sender, seq and timestamp
  // are filled in at the first transmission. `delayMs` sets the earliest start.
  TxQueue::Admit enqueue(TxClass cls, const protocol::Packet& packet, uint32_t nowMs,
                         uint32_t delayMs = 0, uint16_t supersedeKey = 0, uint16_t* handle = nullptr,
                         uint32_t ackPeer = 0, uint64_t ackForFire = 0);

  // Advances the state machine. Call often; it never blocks.
  void tick(uint32_t nowMs);

  // An ACK for one of our frames arrived. True if it confirmed a pending reliable frame.
  bool onAck(uint16_t ackedSeq, uint32_t nowMs, uint32_t sender = 0);
  void cancel(uint16_t handle);
  bool outstanding(uint16_t handle) const;

  MacState state() const { return state_; }
  uint16_t nextSeq() const { return seq_; }
  const MacStats& stats() const { return stats_; }
  const TxQueue& queue() const { return queue_; }
  const TxEntry* active() const { return active_; }

 private:
  void sweep(uint32_t nowMs);
  bool pickNext(uint32_t nowMs);
  void startBackoff(uint32_t nowMs, uint32_t minSlots);
  void stepBackoff(uint32_t nowMs);
  void stepChannelCheck(uint32_t nowMs);
  void stepTransmitting(uint32_t nowMs);
  void startTransmission(uint32_t nowMs);
  void finishReliable(TxEntry& e, uint32_t nowMs);
  void scheduleRetry(TxEntry& e, uint32_t nowMs);
  void drop(TxEntry& e, DropReason reason, uint32_t nowMs);
  void deliver(TxEntry& e, uint32_t nowMs);
  void requeueActive(uint32_t readyAtMs);
  uint32_t airtimeMsFor(const TxEntry& e) const;
  uint32_t randomBelow(uint32_t n);

  MacConfig cfg_;
  transport::Transport& transport_;
  DutyCycleLimiter& duty_;
  PowerControl& apc_;
  RandomFn random_;
  MacListener& listener_;

  TxQueue queue_;
  TxEntry* active_ = nullptr;
  MacState state_ = MacState::Idle;
  uint32_t cwSlots_ = 0;
  uint32_t backoffUntilMs_ = 0;
  uint32_t stateSinceMs_ = 0;
  uint32_t activeAirtimeUs_ = 0;
  bool holdingForBetter_ = false;
  bool holdingForAck_ = false;
  uint16_t seq_ = 0;
  MacStats stats_;
};

}  // namespace drivelink::link
