#include "mac.h"

namespace drivelink::link {

namespace {

// Guards against a transport that never finishes an operation.
constexpr uint32_t CHANNEL_CHECK_TIMEOUT_MS = 50;
constexpr uint32_t TX_TIMEOUT_MARGIN_MS = 500;

bool reached(uint32_t nowMs, uint32_t targetMs) { return static_cast<int32_t>(nowMs - targetMs) >= 0; }

}  // namespace

MacConfig defaultMacConfig(uint32_t nodeId) {
  namespace lc = link_config;
  return MacConfig{nodeId,
                   lc::MAC_SLOT_MS,
                   lc::MAC_CW_MIN_SLOTS,
                   lc::MAC_CW_MAX_SLOTS,
                   lc::MAC_CW_CONTROL_SLOTS,
                   lc::ACK_TIMEOUT_MS,
                   lc::RETRY_BACKOFF_MIN_MS,
                   lc::RETRY_BACKOFF_MAX_MS,
                   lc::MAC_DUTY_RECHECK_MS,
                   lc::CLASS_POLICY};
}

const char* macStateName(MacState s) {
  switch (s) {
    case MacState::Idle:         return "IDLE";
    case MacState::Backoff:      return "BACKOFF";
    case MacState::ChannelCheck: return "CHANNEL_CHECK";
    case MacState::Transmitting: return "TRANSMITTING";
  }
  return "?";
}

Mac::Mac(const MacConfig& config, transport::Transport& transport, DutyCycleLimiter& duty,
         PowerControl& apc, RandomFn random, MacListener& listener)
    : cfg_(config), transport_(transport), duty_(duty), apc_(apc), random_(random), listener_(listener) {}

uint32_t Mac::randomBelow(uint32_t n) { return n == 0 ? 0 : random_() % n; }

uint32_t Mac::airtimeMsFor(const TxEntry& e) const {
  const size_t length = e.encoded ? e.frameLength : protocol::PACKET_OVERHEAD + e.packet.payloadLength;
  return (transport_.airtimeUs(length) + 999) / 1000;
}

TxQueue::Admit Mac::enqueue(TxClass cls, const protocol::Packet& packet, uint32_t nowMs,
                            uint32_t delayMs, uint16_t supersedeKey, uint16_t* handle,
                            uint32_t ackPeer, uint64_t ackForFire) {
  const link_config::ClassPolicy& policy = cfg_.policy[classIndex(cls)];
  TxEntry e;
  e.cls = cls;
  e.ackPeer = ackPeer;
  e.ackForFire = ackForFire;
  e.packet = packet;
  e.supersedeKey = supersedeKey;
  e.enqueuedAtMs = nowMs;
  e.readyAtMs = nowMs + delayMs;
  e.expiresAtMs = nowMs + delayMs + policy.ttlMs;
  e.maxRetries = packet.ackRequested() ? policy.maxRetries : 0;

  TxEntry dropped;
  TxEntry* stored = nullptr;
  const TxQueue::Admit r = queue_.push(e, dropped, &stored);
  if (handle) *handle = stored ? stored->id : 0;
  switch (r) {
    case TxQueue::Admit::Queued:
      stats_.enqueued++;
      break;
    case TxQueue::Admit::Replaced:
      stats_.enqueued++;
      stats_.superseded++;
      listener_.onDropped(dropped, DropReason::Superseded, nowMs);
      break;
    case TxQueue::Admit::Evicted:
      stats_.enqueued++;
      stats_.evicted++;
      listener_.onDropped(dropped, DropReason::Evicted, nowMs);
      break;
    case TxQueue::Admit::Full:
      stats_.rejectedFull++;
      break;
  }
  return r;
}

void Mac::tick(uint32_t nowMs) {
  sweep(nowMs);
  // Several transitions per call, so that a free channel leads straight into transmission
  // (the shorter the gap between the check and the transmission, the fewer collisions).
  for (int guard = 0; guard < 6; ++guard) {
    const MacState before = state_;
    switch (state_) {
      case MacState::Idle:
        if (!pickNext(nowMs)) return;
        break;
      case MacState::Backoff:      stepBackoff(nowMs); break;
      case MacState::ChannelCheck: stepChannelCheck(nowMs); break;
      case MacState::Transmitting: stepTransmitting(nowMs); break;
    }
    if (state_ == before) return;
  }
}

// ACK timeouts (retry or give up) and expiry of stale frames.
void Mac::sweep(uint32_t nowMs) {
  for (TxEntry& e : queue_) {
    if (e.state == EntryState::AwaitingAck && reached(nowMs, e.ackDeadlineMs)) {
      stats_.ackTimeouts++;
      if (e.attempts > e.maxRetries) {
        drop(e, DropReason::RetriesExhausted, nowMs);
      } else if (reached(nowMs, e.expiresAtMs)) {
        drop(e, DropReason::Expired, nowMs);
      } else {
        scheduleRetry(e, nowMs);
      }
      continue;
    }
    const bool waiting = e.state == EntryState::Queued ||
                         (e.state == EntryState::Active && state_ == MacState::Backoff);
    if (waiting && reached(nowMs, e.expiresAtMs)) {
      if (&e == active_) {
        active_ = nullptr;
        state_ = MacState::Idle;
      }
      drop(e, DropReason::Expired, nowMs);
    }
  }
}

void Mac::scheduleRetry(TxEntry& e, uint32_t nowMs) {
  const uint32_t shift = e.attempts > 1 ? (e.attempts - 1 > 8 ? 8 : e.attempts - 1) : 0;
  const uint32_t hi = cfg_.retryBackoffMaxMs << shift;
  const uint32_t lo = cfg_.retryBackoffMinMs;
  e.state = EntryState::Queued;
  e.readyAtMs = nowMs + lo + randomBelow(hi > lo ? hi - lo + 1 : 1);
}

bool Mac::pickNext(uint32_t nowMs) {
  TxEntry* c = queue_.best(nowMs);
  if (c == nullptr) {
    holdingForBetter_ = holdingForAck_ = false;
    return false;
  }
  // Never talk over the ACK we are waiting for. ACKs we owe others may still go.
  if (c->cls != TxClass::Control && queue_.anyAwaitingAck()) {
    if (!holdingForAck_) stats_.holdsForAck++;
    holdingForAck_ = true;
    return false;
  }
  holdingForAck_ = false;

  // Don't start a frame that a better class would have to wait for.
  const uint32_t cw = c->cls == TxClass::Control ? cfg_.cwControlSlots : cfg_.cwMinSlots;
  const uint32_t worstFinishMs = nowMs + (cw - 1) * cfg_.slotMs + airtimeMsFor(*c);
  if (queue_.betterReadyBy(c->cls, worstFinishMs)) {
    if (!holdingForBetter_) stats_.holdsForBetter++;
    holdingForBetter_ = true;
    return false;
  }
  holdingForBetter_ = false;

  active_ = c;
  c->state = EntryState::Active;
  cwSlots_ = cw;
  startBackoff(nowMs, 0);
  return true;
}

// Waits minSlots + uniform[0, CW) slots.
void Mac::startBackoff(uint32_t nowMs, uint32_t minSlots) {
  backoffUntilMs_ = nowMs + (minSlots + randomBelow(cwSlots_)) * cfg_.slotMs;
  state_ = MacState::Backoff;
  stateSinceMs_ = nowMs;
}

void Mac::requeueActive(uint32_t readyAtMs) {
  active_->state = EntryState::Queued;
  active_->readyAtMs = readyAtMs;
  active_ = nullptr;
  state_ = MacState::Idle;
}

void Mac::stepBackoff(uint32_t nowMs) {
  TxEntry& e = *active_;
  if (e.ackedWhileBusy) {  // a late ACK confirmed the frame we were about to re-send
    active_ = nullptr;
    state_ = MacState::Idle;
    deliver(e, nowMs);
    return;
  }
  const TxEntry* better = queue_.best(nowMs);
  if (better != nullptr && better->cls < e.cls) {  // contention only: nothing is on air yet
    stats_.preempted++;
    requeueActive(nowMs);
    return;
  }
  if (!reached(nowMs, backoffUntilMs_)) return;

  // Same hold rule as pickNext(), re-checked now that we are about to occupy the channel:
  // e.g. an ACK we owe becomes ready ACK_TURNAROUND_MS after a frame ends, possibly while
  // this frame was already in backoff. Sending first would delay that ACK past the peer's
  // timeout, and the two nodes' ACKs would then contend with each other.
  const size_t length = e.encoded ? e.frameLength : protocol::PACKET_OVERHEAD + e.packet.payloadLength;
  activeAirtimeUs_ = transport_.airtimeUs(length);
  if (queue_.betterReadyBy(e.cls, nowMs + (activeAirtimeUs_ + 999) / 1000)) {
    stats_.holdsForBetter++;
    requeueActive(nowMs);
    return;
  }
  if (!duty_.allows(activeAirtimeUs_, nowMs)) {
    stats_.dutyDeferrals++;
    requeueActive(nowMs + cfg_.dutyRecheckMs);
    return;
  }

  stats_.channelChecks++;
  if (transport_.startChannelCheck() != transport::Status::Ok) {
    stats_.channelErrors++;
    e.busyCount++;
    startBackoff(nowMs, 1);
    return;
  }
  state_ = MacState::ChannelCheck;
  stateSinceMs_ = nowMs;
}

void Mac::stepChannelCheck(uint32_t nowMs) {
  TxEntry& e = *active_;
  const transport::ChannelState cs = transport_.pollChannelCheck();
  if (cs == transport::ChannelState::Pending && nowMs - stateSinceMs_ <= CHANNEL_CHECK_TIMEOUT_MS) return;
  if (e.cancelled || reached(nowMs, e.expiresAtMs)) {
    active_ = nullptr;
    state_ = MacState::Idle;
    if (e.cancelled) queue_.release(e);
    else drop(e, DropReason::Expired, nowMs);
    return;
  }
  if (e.ackedWhileBusy) {
    active_ = nullptr;
    state_ = MacState::Idle;
    deliver(e, nowMs);
    return;
  }
  if (cs == transport::ChannelState::Free) {
    startTransmission(nowMs);
    return;
  }
  if (cs == transport::ChannelState::Busy) stats_.channelBusy++;
  else stats_.channelErrors++;
  // Busy: binary exponential backoff, at least one slot.
  e.busyCount++;
  const uint32_t cap = e.cls == TxClass::Control ? cfg_.cwMinSlots : cfg_.cwMaxSlots;
  cwSlots_ = cwSlots_ * 2 > cap ? cap : cwSlots_ * 2;
  startBackoff(nowMs, 1);
}

void Mac::startTransmission(uint32_t nowMs) {
  TxEntry& e = *active_;
  const bool first = !e.encoded;
  if (first) {
    e.packet.header.senderId = cfg_.nodeId;
    e.packet.header.seq = seq_;
    e.packet.header.timestampMs = nowMs;
    const size_t length = protocol::encode(e.packet, e.frame, sizeof(e.frame));
    if (length == 0) {
      active_ = nullptr;
      state_ = MacState::Idle;
      drop(e, DropReason::TxRefused, nowMs);
      return;
    }
    e.frameLength = static_cast<uint8_t>(length);
    e.encoded = true;
  }

  e.txPowerDbm = apc_.currentDbm();
  transport_.setTxPowerDbm(e.txPowerDbm);
  const transport::Status st = transport_.startSend(e.frame, e.frameLength);
  if (st != transport::Status::Ok) {
    if (first) e.encoded = false;  // the sequence number is not consumed
    if (st == transport::Status::TxDisabled) {
      stats_.txBlockedByGate++;
      active_ = nullptr;
      state_ = MacState::Idle;
      drop(e, DropReason::TxRefused, nowMs);
    } else {
      stats_.txFailed++;
      requeueActive(nowMs + cfg_.retryBackoffMinMs);  // transient; the TTL bounds the retries
    }
    return;
  }

  if (first) {
    seq_++;
    e.firstTxAtMs = nowMs;
    stats_.txFirstAttempts++;
  } else {
    stats_.retransmissions++;
  }
  e.attempts++;
  e.lastTxAtMs = nowMs;
  stats_.txStarted++;
  duty_.record(activeAirtimeUs_, nowMs);
  stats_.airtimeChargedUs += activeAirtimeUs_;
  state_ = MacState::Transmitting;
  if (first) listener_.onStarted(e, nowMs);
  stateSinceMs_ = nowMs;
}

void Mac::stepTransmitting(uint32_t nowMs) {
  TxEntry& e = *active_;
  transport::TxProgress p = transport_.pollSend();
  if (p == transport::TxProgress::InProgress || p == transport::TxProgress::Idle) {
    if (nowMs - stateSinceMs_ <= airtimeMsFor(e) + TX_TIMEOUT_MARGIN_MS) return;
    p = transport::TxProgress::Failed;  // the transport lost track of it
  }
  active_ = nullptr;
  state_ = MacState::Idle;

  if (e.cancelled) {
    queue_.release(e);
    return;
  }
  if (p == transport::TxProgress::Failed) {
    stats_.txFailed++;
    if (e.ackedWhileBusy) {
      deliver(e, nowMs);
    } else if (!e.reliable()) {
      drop(e, DropReason::TxFailed, nowMs);
    } else if (e.attempts > e.maxRetries) {
      drop(e, DropReason::RetriesExhausted, nowMs);
    } else {
      scheduleRetry(e, nowMs);
    }
    return;
  }

  listener_.onTransmitted(e, nowMs);
  if (e.ackedWhileBusy) {
    deliver(e, nowMs);
  } else if (e.reliable()) {
    e.state = EntryState::AwaitingAck;
    e.ackDeadlineMs = nowMs + cfg_.ackTimeoutMs;
  } else {
    queue_.release(e);
  }
}

bool Mac::outstanding(uint16_t handle) const {
  for (const auto& e : queue_) if (e.state != EntryState::Free && e.id == handle) return true;
  return false;
}

void Mac::cancel(uint16_t handle) {
  for (auto& e : queue_) {
    if (e.state == EntryState::Free || e.id != handle) continue;
    if (&e == active_) {
      if (state_ == MacState::Transmitting || state_ == MacState::ChannelCheck) {
        e.cancelled = true; // finish the transport operation without starting another
        return;
      }
      active_ = nullptr;
      state_ = MacState::Idle;
    }
    queue_.release(e);
    return;
  }
}

bool Mac::onAck(uint16_t ackedSeq, uint32_t nowMs, uint32_t sender) {
  TxEntry* e = queue_.findSent(ackedSeq);
  if (e == nullptr || e->cancelled || (e->ackPeer && e->ackPeer != sender)) {
    stats_.acksUnmatched++;
    return false;
  }
  stats_.acksMatched++;
  if (!e->ackedWhileBusy) listener_.onAckMatched(*e, nowMs);
  if (e == active_) {
    // A late ACK for a frame we are re-sending: finish when the current step allows.
    e->ackedWhileBusy = true;
    if (state_ == MacState::Backoff) stepBackoff(nowMs);
    return true;
  }
  deliver(*e, nowMs);
  return true;
}

void Mac::deliver(TxEntry& e, uint32_t nowMs) {
  stats_.delivered++;
  listener_.onDelivered(e, nowMs);
  queue_.release(e);
}

void Mac::drop(TxEntry& e, DropReason reason, uint32_t nowMs) {
  if (reason == DropReason::Expired) stats_.expiredByClass[classIndex(e.cls)]++;
  if (reason == DropReason::RetriesExhausted) stats_.retriesExhausted++;
  listener_.onDropped(e, reason, nowMs);
  queue_.release(e);
}

}  // namespace drivelink::link
