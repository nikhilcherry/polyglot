// Bounded transmit queue with priority classes. Pure C++: time is passed in.
//
// Classes, best first: CONTROL (ACKs), then the five application classes ALERT, INTENT,
// TELEMETRY, HEARTBEAT (PING/PONG), TEXT/DEBUG.
//   - best(): the ready entry of the best class; FIFO (enqueue time) within a class, so a
//     retry keeps its place ahead of newer messages of the same class.
//   - Stale handling: every entry carries an absolute expiry (enqueue time + class TTL);
//     the MAC drops expired entries instead of sending stale data.
//   - Supersede: an entry with a non-zero supersede key replaces a queued, never-sent entry
//     with the same message type and key (a newer PONG to the same pinger, a newer
//     telemetry sample).
//   - Full queue: a new entry evicts the newest entry of the lowest class, but only if that
//     class is strictly worse than its own. Otherwise the new entry is refused. Low-priority
//     traffic can therefore never keep high-priority traffic out of the queue.
// The queue only stores and orders. Backoff, channel checks, retries and ACK matching are
// the MAC's job (mac.h).
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "protocol/codec.h"

namespace drivelink::link {

enum class TxClass : uint8_t { Control = 0, Alert, Intent, Telemetry, Heartbeat, Text };
constexpr size_t TX_CLASS_COUNT = 6;
const char* txClassName(TxClass c);
inline size_t classIndex(TxClass c) { return static_cast<size_t>(c); }

enum class EntryState : uint8_t {
  Free,
  Queued,       // waiting for readyAtMs, then for the MAC
  Active,       // picked by the MAC: in backoff, channel check or on air
  AwaitingAck,  // transmitted, waiting for the ACK (reliable frames only)
};

enum class DropReason : uint8_t {
  Expired,           // older than its class TTL (stale)
  RetriesExhausted,  // reliable frame: no ACK after 1 + maxRetries attempts
  Evicted,           // pushed out of a full queue by a higher-class frame
  Superseded,        // replaced by a newer frame with the same type and supersede key
  TxRefused,         // refused for good before transmission (RF gate, encode error)
  TxFailed,          // unreliable frame whose transmission failed (no retry)
};
const char* dropReasonName(DropReason r);

struct TxEntry {
  EntryState state = EntryState::Free;
  uint16_t id = 0;  // handle, unique among live entries, never 0 for a used entry
  TxClass cls = TxClass::Text;
  protocol::Packet packet;  // type, flags and payload; seq/timestamp are set on first TX
  uint32_t ackPeer = 0;    // expected ACK header sender (0 = untargeted TEXT)
  uint64_t ackForFire = 0; // local correlation attached only to our outbound FIRE ACK
  bool cancelled = false;
  uint16_t supersedeKey = 0;
  uint32_t enqueuedAtMs = 0;
  uint32_t expiresAtMs = 0;
  uint32_t readyAtMs = 0;  // earliest start of the next attempt
  uint8_t maxRetries = 0;
  uint8_t attempts = 0;    // transmissions so far
  uint8_t busyCount = 0;   // busy channel checks, all attempts
  uint32_t firstTxAtMs = 0;
  uint32_t lastTxAtMs = 0;
  uint32_t ackDeadlineMs = 0;
  int8_t txPowerDbm = 0;   // power of the last transmission
  bool encoded = false;    // frame[] holds the bytes; every retry re-sends them unchanged
  bool ackedWhileBusy = false;
  uint8_t frameLength = 0;
  uint8_t frame[protocol::MAX_PACKET_SIZE] = {};

  bool reliable() const { return packet.ackRequested(); }
  uint16_t seq() const { return packet.header.seq; }
};

class TxQueue {
 public:
  static constexpr size_t CAPACITY = 8;

  enum class Admit : uint8_t {
    Queued,
    Replaced,  // superseded an older entry (`dropped` holds it)
    Evicted,   // evicted a lower-class entry to make room (`dropped` holds it)
    Full,      // refused: the queue is full of equal or better classes
  };

  // Copies `entry` in (state is set to Queued, id assigned). On Replaced/Evicted, `dropped`
  // receives a copy of the removed entry. Returns the stored entry via `stored` (or null).
  Admit push(const TxEntry& entry, TxEntry& dropped, TxEntry** stored);

  // Best Queued entry whose readyAtMs has been reached, or null.
  TxEntry* best(uint32_t nowMs);
  // True if a Queued entry of a strictly better class than `cls` becomes ready at or before
  // `untilMs` (it may be ready already).
  bool betterReadyBy(TxClass cls, uint32_t untilMs) const;
  bool anyAwaitingAck() const;
  // A reliable, already transmitted entry with this sequence number (any state but Free).
  TxEntry* findSent(uint16_t seq);
  void release(TxEntry& e) { e = TxEntry(); }

  size_t size() const;
  size_t sizeOfClass(TxClass c) const;
  TxEntry* begin() { return entries_; }
  TxEntry* end() { return entries_ + CAPACITY; }
  const TxEntry* begin() const { return entries_; }
  const TxEntry* end() const { return entries_ + CAPACITY; }

 private:
  TxEntry entries_[CAPACITY];
  uint16_t nextId_ = 1;
};

}  // namespace drivelink::link
