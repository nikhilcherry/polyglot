// Per-sender duplicate / stale-packet detection based on the 16-bit sequence number.
// Pure C++: no Arduino. Time is passed in, so it is fully testable.
//
// For each sender it keeps the highest sequence number seen plus a 32-entry bitmap of
// recently seen ones (a sliding window, as in IPsec anti-replay). Sequence numbers are
// compared with wrap-around (serial number) arithmetic.
//
// Sender restarts: a rebooted sender's sequence starts again at a random value (see the
// sender side). A sequence number far behind the window is accepted as a restart ONLY if
// the sender's uptime timestamp is no larger than the local time since its newest packet
// arrived (plus a small slack). A rebooted sender must satisfy this, but a merely old or
// delayed packet carries the large uptime of its era and does not. Otherwise: too old.
// State for a sender that has been silent for STATE_EXPIRY_MS is forgotten.
//
// NOT a security mechanism: every input is unauthenticated, so an attacker can trivially
// forge a "restart". Authenticated replay protection is Phase 3.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace drivelink::link {

enum class SeqVerdict : uint8_t {
  New,              // first packet from this sender, or newer than anything seen
  Late,             // older than the newest, inside the window, not seen before: accept
  SenderRestarted,  // far behind the window, uptime proves a reboot: state reset, accept
  Duplicate,        // seen before: drop
  TooOld,           // behind the window with no evidence of a restart: drop
};

const char* seqVerdictName(SeqVerdict v);
inline bool isAccepted(SeqVerdict v) {
  return v == SeqVerdict::New || v == SeqVerdict::Late || v == SeqVerdict::SenderRestarted;
}

class DuplicateFilter {
 public:
  static constexpr size_t MAX_SENDERS = 8;
  static constexpr uint16_t WINDOW = 32;
  static constexpr uint32_t STATE_EXPIRY_MS = 60000;
  static constexpr uint32_t RESTART_SLACK_MS = 1000;  // airtime, processing, boot jitter

  SeqVerdict check(uint32_t senderId, uint16_t seq, uint32_t senderTimestampMs, uint32_t nowMs);
  void reset();

 private:
  struct Entry {
    bool used = false;
    uint32_t senderId = 0;
    uint16_t highestSeq = 0;
    uint32_t seenBits = 0;  // bit i set => (highestSeq - i) seen
    uint32_t highestTimestampMs = 0;  // sender uptime carried by highestSeq
    uint32_t highestRxMs = 0;         // local time highestSeq arrived
    uint32_t lastSeenMs = 0;
  };

  Entry& entryFor(uint32_t senderId, uint32_t nowMs, bool& isFresh);
  static void restart(Entry& e, uint16_t seq, uint32_t senderTimestampMs, uint32_t nowMs);

  Entry entries_[MAX_SENDERS];
};

}  // namespace drivelink::link
