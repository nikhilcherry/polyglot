// Link layer: PING/PONG link supervision, reliable TEXT, ACKs. Pure C++: time and
// randomness are injected, and the medium is any transport::Transport. Every frame goes
// through the MAC (mac.h): priority queue, listen-before-talk, duty-cycle limiter, APC power.
//
// Own ping cycle (class HEARTBEAT):
//   IDLE --(next ping due)--> PING queued --(PING on air)--> AWAITING_PONG --(all expected
//   peers answered or pongTimeout)--> cycle closed: per-peer PDR/RTT/timeouts updated, APC
//   run --> IDLE. The next ping is due at interval +/- random jitter (desynchronises nodes).
//   If the PING never gets on air (duty-cycle budget, busy channel until it expires, TX gate)
//   no cycle opens and nothing is counted as lost.
// Answering: an accepted PING queues a PONG after a short random delay. The PONG echoes the
//   ping's seq/timestamp and our RSSI/SNR of it. A newer PING from the same node supersedes
//   a PONG that has not been sent yet.
// TEXT (class TEXT/DEBUG): sent with ACK_REQUESTED; the MAC retries until ACKed, out of
//   retries, or expired, and reports the outcome (TextOutcome).
// Receiving a frame with ACK_REQUESTED: ACK queued (class CONTROL) after the turnaround.
//   A duplicate of such a frame (our ACK was lost) is ACKed again but NOT delivered again.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "link/duty_cycle.h"
#include "link/mac.h"
#include "link/peer_table.h"
#include "link/power_control.h"
#include "protocol/ack_payload.h"
#include "protocol/codec.h"
#include "protocol/polyglot_payload.h"
#include "protocol/diag_payload.h"
#include "transport/transport.h"

namespace drivelink::link {

struct LinkConfig {
  uint32_t nodeId;
  uint32_t pingIntervalMs;
  uint32_t pingJitterMs;
  uint32_t pongTimeoutMs;
  uint32_t pongDelayMinMs;
  uint32_t pongDelayMaxMs;
  uint32_t ackTurnaroundMs;
};

enum class PingPhase : uint8_t { Idle, AwaitingPong };
const char* pingPhaseName(PingPhase p);

enum class SubmitResult : uint8_t { Queued, QueueFull, Invalid };
const char* submitResultName(SubmitResult r);

struct LinkStats {
  uint32_t pingsSent = 0;
  uint32_t pongsSent = 0;
  uint32_t pingsReceived = 0;
  uint32_t pongsReceived = 0;     // PONGs answering OUR pings, matched in time
  uint32_t pongsLate = 0;         // answering our pings, but outside the open cycle
  uint32_t pongsOverheard = 0;    // PONGs answering someone else
  uint32_t badPayloads = 0;       // known type, malformed payload
  uint32_t pingCycles = 0;
  uint32_t pongTimeouts = 0;      // expected peer did not answer within pongTimeoutMs
  uint32_t pingsDropped = 0;      // never got on air (expired, duty, gate)
  uint32_t pongsDropped = 0;
  uint32_t linkLostEvents = 0;
  uint32_t textsQueued = 0;
  uint32_t textsRejected = 0;     // queue full
  uint32_t textsSent = 0;         // first transmissions
  uint32_t textsDelivered = 0;    // confirmed by ACK
  uint32_t textsFailed = 0;       // retries exhausted / expired / evicted
  uint32_t textsReceived = 0;     // delivered to the application (each message once)
  uint32_t duplicatesSuppressed = 0;  // repeated ACK_REQUESTED frames: re-ACKed, not delivered
  uint32_t acksSent = 0;
  uint32_t acksReceived = 0;
  uint32_t acksForOthers = 0;
  uint32_t acksUnmatched = 0;     // duplicate or late ACKs
  uint32_t acksDropped = 0;
};

// Last TEXT message received (or queued by us), NUL-terminated for display.
struct TextEvent {
  bool valid = false;
  bool outgoing = false;
  uint32_t peerId = 0;  // sender (incoming) or 0 (outgoing)
  uint16_t seq = 0;     // incoming only; outgoing seqs are assigned on transmission
  uint32_t atMs = 0;
  uint32_t count = 0;   // bumps on every new event, so callers can spot changes
  char text[protocol::MAX_PAYLOAD + 1] = "";
};

// One MAC-level event, for logs and bench analysis.
struct TxEvent {
  enum class Kind : uint8_t { Transmitted, Delivered, Dropped };
  Kind kind = Kind::Transmitted;
  protocol::MessageType type = protocol::MessageType::Ping;
  TxClass cls = TxClass::Text;
  uint16_t seq = 0;
  uint8_t attempts = 0;
  uint8_t busyCount = 0;
  int8_t powerDbm = 0;
  DropReason reason = DropReason::Expired;
  uint32_t atMs = 0;
  uint32_t ageMs = 0;           // now - enqueue time
  uint32_t sinceFirstTxMs = 0;  // now - first transmission (0 if never sent)
  uint8_t payloadLength = 0;    // actual on-wire payload length for airtime logs
  uint8_t textLength = 0;       // TEXT only: payload, for matching in bench logs
  char text[protocol::MAX_PAYLOAD + 1] = "";
};
const char* txEventKindName(TxEvent::Kind k);

// Snapshot of the last received frame, for logs and the OLED.
struct LinkEvent {
  bool valid = false;
  protocol::MessageType type = protocol::MessageType::Ping;
  bool outgoing = false;
  uint32_t peerId = 0;
  uint16_t seq = 0;
  uint32_t atMs = 0;
};

// All callbacks are synchronous on the link loop. Never perform flash, Wi-Fi
// or display I/O in a callback. ACK completion is reported only on TX_DONE.
class LightListener {
 public:
  virtual ~LightListener() = default;
  // Return true to queue an ACK. Hardware bounds first receipt against its
  // last observation of a clear interrupt line.
  virtual bool onFire(const protocol::lights::Message&, uint32_t now,
                      uint32_t receiptUncertaintyMs) = 0;
  virtual void onResult(const protocol::lights::Message&, uint32_t now) = 0;
  virtual void onFireStarted(uint16_t handle, uint16_t seq, uint32_t now) = 0;
  virtual void onFireDelivered(uint16_t handle, uint32_t now) = 0;
  virtual void onFireDropped(uint16_t handle, uint32_t now) = 0;
  virtual void onFireAckDone(uint64_t id, uint16_t seq, uint32_t now, uint32_t txStartedMs) = 0;
};

class LinkManager : private MacListener {
 public:
  using RandomFn = uint32_t (*)();

  LinkManager(const LinkConfig& config, const MacConfig& macConfig, transport::Transport& transport,
              DutyCycleLimiter& duty, PowerControl& apc, PeerTable& peers, RandomFn random);

  // Picks a random initial sequence number and schedules the first ping.
  void begin(uint32_t nowMs);
  // Drives timers and the MAC. Never blocks.
  void tick(uint32_t nowMs);
  // Feed every packet the receive pipeline ACCEPTED, with its link quality.
  void onPacket(const protocol::Packet& packet, const transport::LinkQuality& quality, uint32_t nowMs,
                uint32_t receiptUncertaintyMs = 0);
  // Feed every packet the receive pipeline rejected as a DUPLICATE (decoded packet).
  void onDuplicate(const protocol::Packet& packet, const transport::LinkQuality& quality, uint32_t nowMs);
  // Queues one TEXT message (truncated to MAX_PAYLOAD bytes). reliable = ACK + retries;
  // false = fire and forget (the pre-v0.2 behaviour, kept for comparison tests).
  SubmitResult sendText(const char* text, size_t length, uint32_t nowMs, bool reliable = true,
                        uint32_t ackPeer = 0, uint16_t* handle = nullptr);
  void cancelText(uint16_t handle) { mac_.cancel(handle); }

  void listenLights(LightListener* listener) { lights_ = listener; }
#ifdef POLYGLOT_AC_REMOTE
  // The AC application correlates and authenticates its own receipts. This
  // queue uses the normal MAC, fresh intent TTL, channel and airtime gates.
  void queueAc(const protocol::Packet& packet, uint32_t now) {
    mac_.enqueue(TxClass::Intent, packet, now, 0, 0xAC01);
  }
#endif
  uint16_t sendLights(const protocol::lights::Message& m, bool fire, uint32_t now);
  void cancelLights(uint16_t handle) { mac_.cancel(handle); }
  bool lightsOutstanding(uint16_t handle) const { return mac_.outstanding(handle); }
  uint32_t nodeId() const { return cfg_.nodeId; }

  // Drains MAC events in order. Returns false when there are none.
  bool popEvent(TxEvent& out);
  uint32_t eventsLost() const { return eventsLost_; }

  PingPhase phase() const { return phase_; }
  const LinkStats& stats() const { return stats_; }
  const MacStats& macStats() const { return mac_.stats(); }
  const Mac& mac() const { return mac_; }
  const LinkEvent& lastRx() const { return lastRx_; }
  const TextEvent& lastText() const { return lastText_; }
  uint16_t nextSeq() const { return mac_.nextSeq(); }
  uint32_t nextPingAtMs() const { return nextPingAtMs_; }
  ApcAction lastApcAction() const { return apc_.lastAction(); }

 private:
  static constexpr size_t EVENT_RING = 16;

  struct Expected {
    uint32_t peerId = 0;
    bool answered = false;
    bool hasMargin = false;
    float marginDb = 0.0f;
  };

  LightListener* lights_ = nullptr;
  // MacListener
  void onStarted(const TxEntry& e, uint32_t nowMs) override;
  void onAckMatched(const TxEntry& e, uint32_t nowMs) override;
  void onTransmitted(const TxEntry& e, uint32_t nowMs) override;
  void onDelivered(const TxEntry& e, uint32_t nowMs) override;
  void onDropped(const TxEntry& e, DropReason reason, uint32_t nowMs) override;

  void queuePing(uint32_t nowMs);
  void openPingCycle(const TxEntry& ping);
  void closePingCycle(uint32_t nowMs);
  void handlePing(const protocol::Packet& packet, const transport::LinkQuality& quality, uint32_t nowMs);
  void handlePong(const protocol::Packet& packet, uint32_t nowMs);
  void handleAck(const protocol::Packet& packet, uint32_t nowMs);
  void queueAck(const protocol::Packet& packet, const transport::LinkQuality& quality, uint32_t nowMs,
                uint64_t fireId = 0);
  void storeText(bool outgoing, uint32_t peerId, uint16_t seq, const uint8_t* data, size_t length,
                 uint32_t nowMs);
  void pushEvent(TxEvent::Kind kind, const TxEntry& e, DropReason reason, uint32_t nowMs);
  void scheduleNextPing(uint32_t nowMs);
  uint32_t randomBetween(uint32_t lo, uint32_t hi);

  LinkConfig cfg_;
  PowerControl& apc_;
  PeerTable& peers_;
  RandomFn random_;
  Mac mac_;

  uint32_t nextPingAtMs_ = 0;
  PingPhase phase_ = PingPhase::Idle;

  // Open ping cycle
  uint16_t pingSeq_ = 0;
  uint32_t pingSentAtMs_ = 0;
  int8_t pingPowerDbm_ = 0;
  Expected expected_[PeerTable::MAX_PEERS];
  size_t expectedCount_ = 0;

  bool wasConnected_ = false;

  LinkStats stats_;
  LinkEvent lastRx_;
  TextEvent lastText_;
  TxEvent events_[EVENT_RING];
  size_t eventHead_ = 0;
  size_t eventCount_ = 0;
  uint32_t eventsLost_ = 0;
};

}  // namespace drivelink::link
