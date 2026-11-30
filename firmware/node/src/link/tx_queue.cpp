#include "tx_queue.h"

namespace drivelink::link {

namespace {

bool reached(uint32_t nowMs, uint32_t targetMs) { return static_cast<int32_t>(nowMs - targetMs) >= 0; }
bool before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

}  // namespace

const char* txClassName(TxClass c) {
  switch (c) {
    case TxClass::Control:   return "CONTROL";
    case TxClass::Alert:     return "ALERT";
    case TxClass::Intent:    return "INTENT";
    case TxClass::Telemetry: return "TELEMETRY";
    case TxClass::Heartbeat: return "HEARTBEAT";
    case TxClass::Text:      return "TEXT";
  }
  return "?";
}

const char* dropReasonName(DropReason r) {
  switch (r) {
    case DropReason::Expired:          return "EXPIRED";
    case DropReason::RetriesExhausted: return "RETRIES_EXHAUSTED";
    case DropReason::Evicted:          return "EVICTED";
    case DropReason::Superseded:       return "SUPERSEDED";
    case DropReason::TxRefused:        return "TX_REFUSED";
    case DropReason::TxFailed:         return "TX_FAILED";
  }
  return "?";
}

TxQueue::Admit TxQueue::push(const TxEntry& entry, TxEntry& dropped, TxEntry** stored) {
  if (stored != nullptr) *stored = nullptr;
  Admit result = Admit::Queued;
  TxEntry* slot = nullptr;

  // 1. Supersede a queued, never-sent entry with the same type and key.
  if (entry.supersedeKey != 0) {
    for (TxEntry& e : entries_) {
      if (e.state == EntryState::Queued && e.attempts == 0 && e.supersedeKey == entry.supersedeKey &&
          e.packet.header.type == entry.packet.header.type) {
        dropped = e;
        slot = &e;
        result = Admit::Replaced;
        break;
      }
    }
  }

  // 2. A free slot.
  if (slot == nullptr) {
    for (TxEntry& e : entries_) {
      if (e.state == EntryState::Free) {
        slot = &e;
        break;
      }
    }
  }

  // 3. Evict the newest entry of the worst class, if that class is strictly worse.
  if (slot == nullptr) {
    TxEntry* victim = nullptr;
    for (TxEntry& e : entries_) {
      if (e.state == EntryState::Active) continue;  // never pull a frame off the air
      if (static_cast<uint8_t>(e.cls) <= static_cast<uint8_t>(entry.cls)) continue;
      if (victim == nullptr || e.cls > victim->cls ||
          (e.cls == victim->cls && before(victim->enqueuedAtMs, e.enqueuedAtMs))) {
        victim = &e;
      }
    }
    if (victim == nullptr) return Admit::Full;
    dropped = *victim;
    slot = victim;
    result = Admit::Evicted;
  }

  *slot = entry;
  slot->state = EntryState::Queued;
  slot->id = nextId_++;
  if (nextId_ == 0) nextId_ = 1;
  if (stored != nullptr) *stored = slot;
  return result;
}

TxEntry* TxQueue::best(uint32_t nowMs) {
  TxEntry* best = nullptr;
  for (TxEntry& e : entries_) {
    if (e.state != EntryState::Queued || !reached(nowMs, e.readyAtMs)) continue;
    if (best == nullptr || e.cls < best->cls ||
        (e.cls == best->cls && before(e.enqueuedAtMs, best->enqueuedAtMs))) {
      best = &e;
    }
  }
  return best;
}

bool TxQueue::betterReadyBy(TxClass cls, uint32_t untilMs) const {
  for (const TxEntry& e : entries_) {
    if (e.state == EntryState::Queued && e.cls < cls && reached(untilMs, e.readyAtMs)) return true;
  }
  return false;
}

bool TxQueue::anyAwaitingAck() const {
  for (const TxEntry& e : entries_) {
    if (e.state == EntryState::AwaitingAck) return true;
  }
  return false;
}

TxEntry* TxQueue::findSent(uint16_t seq) {
  for (TxEntry& e : entries_) {
    if (e.state != EntryState::Free && e.encoded && e.attempts > 0 && e.reliable() && e.seq() == seq) {
      return &e;
    }
  }
  return nullptr;
}

size_t TxQueue::size() const {
  size_t n = 0;
  for (const TxEntry& e : entries_) n += e.state != EntryState::Free;
  return n;
}

size_t TxQueue::sizeOfClass(TxClass c) const {
  size_t n = 0;
  for (const TxEntry& e : entries_) n += e.state != EntryState::Free && e.cls == c;
  return n;
}

}  // namespace drivelink::link
