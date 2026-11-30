#include "duplicate_filter.h"

namespace drivelink::link {

const char* seqVerdictName(SeqVerdict v) {
  switch (v) {
    case SeqVerdict::New:             return "NEW";
    case SeqVerdict::Late:            return "LATE";
    case SeqVerdict::SenderRestarted: return "SENDER_RESTARTED";
    case SeqVerdict::Duplicate:       return "DUPLICATE";
    case SeqVerdict::TooOld:          return "TOO_OLD";
  }
  return "?";
}

void DuplicateFilter::reset() {
  for (Entry& e : entries_) e = Entry{};
}

void DuplicateFilter::restart(Entry& e, uint16_t seq, uint32_t senderTimestampMs, uint32_t nowMs) {
  e.highestSeq = seq;
  e.seenBits = 1;
  e.highestTimestampMs = senderTimestampMs;
  e.highestRxMs = nowMs;
}

DuplicateFilter::Entry& DuplicateFilter::entryFor(uint32_t senderId, uint32_t nowMs, bool& isFresh) {
  Entry* oldest = &entries_[0];
  for (Entry& e : entries_) {
    if (e.used && e.senderId == senderId) {
      isFresh = (nowMs - e.lastSeenMs) > STATE_EXPIRY_MS;
      return e;
    }
  }
  // Not tracked: take a free slot, else evict the least recently seen sender.
  for (Entry& e : entries_) {
    if (!e.used) {
      oldest = &e;
      break;
    }
    if ((nowMs - e.lastSeenMs) > (nowMs - oldest->lastSeenMs)) oldest = &e;
  }
  *oldest = Entry{};
  oldest->used = true;
  oldest->senderId = senderId;
  isFresh = true;
  return *oldest;
}

SeqVerdict DuplicateFilter::check(uint32_t senderId, uint16_t seq, uint32_t senderTimestampMs,
                                  uint32_t nowMs) {
  bool isFresh = false;
  Entry& e = entryFor(senderId, nowMs, isFresh);
  e.lastSeenMs = nowMs;

  if (isFresh) {
    restart(e, seq, senderTimestampMs, nowMs);
    return SeqVerdict::New;
  }

  // Signed distance from the newest seen sequence number, with 16-bit wrap-around.
  const int16_t ahead = static_cast<int16_t>(static_cast<uint16_t>(seq - e.highestSeq));

  if (ahead > 0) {
    e.seenBits = (ahead >= 32) ? 1u : ((e.seenBits << ahead) | 1u);
    e.highestSeq = seq;
    e.highestTimestampMs = senderTimestampMs;
    e.highestRxMs = nowMs;
    return SeqVerdict::New;
  }

  const uint16_t behind = static_cast<uint16_t>(-ahead);
  if (behind < WINDOW) {
    const uint32_t bit = 1u << behind;
    if (e.seenBits & bit) return SeqVerdict::Duplicate;
    e.seenBits |= bit;
    return SeqVerdict::Late;
  }

  // Far behind the window: a restart only if the sender cannot have been running since
  // its newest packet arrived, i.e. its uptime is shorter than the time elapsed since.
  const uint32_t sinceHighestMs = nowMs - e.highestRxMs;
  if (senderTimestampMs < e.highestTimestampMs &&
      senderTimestampMs <= sinceHighestMs + RESTART_SLACK_MS) {
    restart(e, seq, senderTimestampMs, nowMs);
    return SeqVerdict::SenderRestarted;
  }
  return SeqVerdict::TooOld;
}

}  // namespace drivelink::link
