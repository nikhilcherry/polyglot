#include "link_manager.h"

namespace drivelink::link {

namespace {

// True if `nowMs` is at or after `targetMs`, robust to 32-bit millis() wrap-around.
bool reached(uint32_t nowMs, uint32_t targetMs) {
  return static_cast<int32_t>(nowMs - targetMs) >= 0;
}

constexpr uint16_t PING_SUPERSEDE_KEY = 1;  // at most one PING queued

// Non-zero key per pinger: a newer PING from the same node replaces an unsent PONG.
uint16_t pongKey(uint32_t pingerId) {
  const uint16_t k = static_cast<uint16_t>(pingerId ^ (pingerId >> 16));
  return k == 0 ? 1 : k;
}

// Non-zero key per acknowledged seq: never two ACKs for the same frame in the queue.
uint16_t ackKey(uint16_t seq) { return seq == 0 ? 0xFFFF : seq; }

}  // namespace

const char* pingPhaseName(PingPhase p) {
  switch (p) {
    case PingPhase::Idle:         return "IDLE";
    case PingPhase::AwaitingPong: return "AWAITING_PONG";
  }
  return "?";
}

const char* submitResultName(SubmitResult r) {
  switch (r) {
    case SubmitResult::Queued:    return "QUEUED";
    case SubmitResult::QueueFull: return "QUEUE_FULL";
    case SubmitResult::Invalid:   return "INVALID";
  }
  return "?";
}

const char* txEventKindName(TxEvent::Kind k) {
  switch (k) {
    case TxEvent::Kind::Transmitted: return "TX";
    case TxEvent::Kind::Delivered:   return "DELIVERED";
    case TxEvent::Kind::Dropped:     return "DROPPED";
  }
  return "?";
}

LinkManager::LinkManager(const LinkConfig& config, const MacConfig& macConfig,
                         transport::Transport& transport, DutyCycleLimiter& duty, PowerControl& apc,
                         PeerTable& peers, RandomFn random)
    : cfg_(config),
      apc_(apc),
      peers_(peers),
      random_(random),
      mac_(macConfig, transport, duty, apc, random, *this) {}

uint32_t LinkManager::randomBetween(uint32_t lo, uint32_t hi) {
  if (hi <= lo) return lo;
  return lo + random_() % (hi - lo + 1);
}

void LinkManager::begin(uint32_t nowMs) {
  // Random start: after a reboot our sequence numbers don't collide with the old run
  // in peers' duplicate filters (see duplicate_filter.h).
  mac_.begin(static_cast<uint16_t>(random_()));
  // First ping after a random fraction of an interval, so nodes booted together desync.
  nextPingAtMs_ = nowMs + randomBetween(cfg_.pingIntervalMs / 10, cfg_.pingIntervalMs);
}

void LinkManager::scheduleNextPing(uint32_t nowMs) {
  const uint32_t lo = cfg_.pingIntervalMs - cfg_.pingJitterMs;
  const uint32_t hi = cfg_.pingIntervalMs + cfg_.pingJitterMs;
  nextPingAtMs_ = nowMs + randomBetween(lo, hi);
}

void LinkManager::queuePing(uint32_t nowMs) {
  scheduleNextPing(nowMs);
  protocol::Packet ping;
  ping.header.type = protocol::MessageType::Ping;
  ping.payloadLength = protocol::PING_PAYLOAD_SIZE;
  mac_.enqueue(TxClass::Heartbeat, ping, nowMs, 0, PING_SUPERSEDE_KEY);
}

void LinkManager::openPingCycle(const TxEntry& ping) {
  stats_.pingsSent++;
  phase_ = PingPhase::AwaitingPong;
  pingSeq_ = ping.seq();
  pingSentAtMs_ = ping.packet.header.timestampMs;  // = transmission start
  pingPowerDbm_ = ping.txPowerDbm;

  // Peers we expect an answer from: everyone currently connected.
  expectedCount_ = 0;
  for (PeerInfo& p : peers_) {
    if (peers_.isConnected(p, pingSentAtMs_) && expectedCount_ < PeerTable::MAX_PEERS) {
      expected_[expectedCount_++] = Expected{p.id, false, false, 0.0f};
    }
  }
}

void LinkManager::closePingCycle(uint32_t nowMs) {
  (void)nowMs;
  stats_.pingCycles++;
  ApcCycleInput apcIn;
  apcIn.powerUsedDbm = pingPowerDbm_;
  for (size_t i = 0; i < expectedCount_; ++i) {
    const Expected& e = expected_[i];
    PeerInfo* p = peers_.find(e.peerId);
    if (p != nullptr) p->recordPingOutcome(e.answered);
    if (!e.answered) {
      stats_.pongTimeouts++;
      apcIn.anyMissed = true;
    } else if (e.hasMargin) {
      if (!apcIn.anyReport || e.marginDb < apcIn.worstMarginDb) apcIn.worstMarginDb = e.marginDb;
      apcIn.anyReport = true;
    }
  }
  apc_.onCycle(apcIn);
  phase_ = PingPhase::Idle;
  expectedCount_ = 0;
}

void LinkManager::tick(uint32_t nowMs) {
  if (phase_ == PingPhase::AwaitingPong && reached(nowMs, pingSentAtMs_ + cfg_.pongTimeoutMs)) {
    closePingCycle(nowMs);
  }
  if (phase_ == PingPhase::Idle && reached(nowMs, nextPingAtMs_)) queuePing(nowMs);

  mac_.tick(nowMs);

  peers_.expire(nowMs);

  // Edge-triggered link loss: re-acquire at full (prototype-capped) power.
  const bool connected = peers_.overall(nowMs) == LinkState::Connected;
  if (wasConnected_ && !connected) {
    stats_.linkLostEvents++;
    apc_.onLinkLost();
  }
  wasConnected_ = connected;
}

// ---- MAC callbacks --------------------------------------------------------------------

uint16_t LinkManager::sendLights(const protocol::lights::Message& m, bool fire, uint32_t now) {
  auto p = protocol::lights::packet(m, fire);
  p.header.senderId = cfg_.nodeId;
  const auto peer = protocol::lights::enrolled(fire ? 'B' : 'A');
  protocol::lights::Message check;
  if (!lights_ || !protocol::lights::decode(p, peer, check)) return 0;
  uint16_t handle = 0;
  mac_.enqueue(TxClass::Alert, p, now, 0, 0, &handle, fire ? peer : 0);
  return handle;
}

void LinkManager::onStarted(const TxEntry& e, uint32_t nowMs) {
  if (lights_ && e.packet.header.type == protocol::MessageType::Polyglot && e.ackPeer) lights_->onFireStarted(e.id, e.seq(), nowMs);
}

void LinkManager::onTransmitted(const TxEntry& e, uint32_t nowMs) {
  switch (e.packet.header.type) {
    case protocol::MessageType::Ping:
      if (phase_ == PingPhase::Idle) openPingCycle(e);
      break;
    case protocol::MessageType::Pong: stats_.pongsSent++; break;
    case protocol::MessageType::Text:
      if (e.attempts == 1) stats_.textsSent++;
      break;
    case protocol::MessageType::Polyglot: break;
    case protocol::MessageType::Ack: {
      stats_.acksSent++;
      protocol::AckPayload ack;
      if (lights_ && e.ackForFire && protocol::readAckPayload(e.packet, ack)) {
        lights_->onFireAckDone(e.ackForFire, ack.ackedSeq, nowMs, e.lastTxAtMs);
      }
      break;
    }
  }
  pushEvent(TxEvent::Kind::Transmitted, e, DropReason::Expired, nowMs);
}

void LinkManager::onAckMatched(const TxEntry& e, uint32_t nowMs) {
  if (lights_ && e.packet.header.type == protocol::MessageType::Polyglot && e.ackPeer) lights_->onFireDelivered(e.id, nowMs);
}

void LinkManager::onDelivered(const TxEntry& e, uint32_t nowMs) {
  if (e.packet.header.type == protocol::MessageType::Text) stats_.textsDelivered++;
  pushEvent(TxEvent::Kind::Delivered, e, DropReason::Expired, nowMs);
}

void LinkManager::onDropped(const TxEntry& e, DropReason reason, uint32_t nowMs) {
  switch (e.packet.header.type) {
    case protocol::MessageType::Polyglot:
      if (lights_ && e.ackPeer) lights_->onFireDropped(e.id, nowMs);
      break;
    case protocol::MessageType::Ping: stats_.pingsDropped++; break;
    case protocol::MessageType::Pong: stats_.pongsDropped++; break;
    case protocol::MessageType::Text: stats_.textsFailed++; break;
    case protocol::MessageType::Ack:  stats_.acksDropped++; break;
  }
  pushEvent(TxEvent::Kind::Dropped, e, reason, nowMs);
}

void LinkManager::pushEvent(TxEvent::Kind kind, const TxEntry& e, DropReason reason, uint32_t nowMs) {
  if (eventCount_ == EVENT_RING) {  // overwrite the oldest
    eventHead_ = (eventHead_ + 1) % EVENT_RING;
    eventCount_--;
    eventsLost_++;
  }
  TxEvent& ev = events_[(eventHead_ + eventCount_) % EVENT_RING];
  eventCount_++;
  ev = TxEvent{};
  ev.kind = kind;
  ev.type = e.packet.header.type;
  ev.payloadLength = e.packet.payloadLength;
  ev.cls = e.cls;
  ev.seq = e.encoded ? e.seq() : 0;
  ev.attempts = e.attempts;
  ev.busyCount = e.busyCount;
  ev.powerDbm = e.txPowerDbm;
  ev.reason = reason;
  ev.atMs = nowMs;
  ev.ageMs = nowMs - e.enqueuedAtMs;
  ev.sinceFirstTxMs = e.attempts > 0 ? nowMs - e.firstTxAtMs : 0;
  if (e.packet.header.type == protocol::MessageType::Text) {
    ev.textLength = e.packet.payloadLength;
    for (size_t i = 0; i < ev.textLength; ++i) ev.text[i] = static_cast<char>(e.packet.payload[i]);
    ev.text[ev.textLength] = 0;
  }
}

bool LinkManager::popEvent(TxEvent& out) {
  if (eventCount_ == 0) return false;
  out = events_[eventHead_];
  eventHead_ = (eventHead_ + 1) % EVENT_RING;
  eventCount_--;
  return true;
}

// ---- Receive side ---------------------------------------------------------------------

void LinkManager::handlePing(const protocol::Packet& packet, const transport::LinkQuality& quality,
                             uint32_t nowMs) {
  if (!protocol::isValidPing(packet)) {
    stats_.badPayloads++;
    return;
  }
  stats_.pingsReceived++;

  protocol::PongPayload reply;
  reply.pingSenderId = packet.header.senderId;
  reply.pingSeq = packet.header.seq;
  reply.pingTimestampMs = packet.header.timestampMs;
  reply.pingRssiDbm = quality.valid ? protocol::rssiToWire(quality.rssiDbm) : 0;
  reply.pingSnrQuarterDb = quality.valid ? protocol::snrToWire(quality.snrDb) : 0;

  protocol::Packet pong;
  pong.header.type = protocol::MessageType::Pong;
  protocol::writePongPayload(reply, pong);
  mac_.enqueue(TxClass::Heartbeat, pong, nowMs,
               randomBetween(cfg_.pongDelayMinMs, cfg_.pongDelayMaxMs), pongKey(packet.header.senderId));
}

void LinkManager::handlePong(const protocol::Packet& packet, uint32_t nowMs) {
  protocol::PongPayload pong;
  if (!protocol::readPongPayload(packet, pong)) {
    stats_.badPayloads++;
    return;
  }
  if (pong.pingSenderId != cfg_.nodeId) {
    stats_.pongsOverheard++;
    return;
  }

  const bool matchesOpenCycle = phase_ == PingPhase::AwaitingPong && pong.pingSeq == pingSeq_ &&
                                pong.pingTimestampMs == pingSentAtMs_;
  if (!matchesOpenCycle) {
    stats_.pongsLate++;
    return;
  }
  stats_.pongsReceived++;

  PeerInfo* peer = peers_.find(packet.header.senderId);  // created by onPacket already
  const float peerRssi = static_cast<float>(pong.pingRssiDbm);
  const float peerSnr = protocol::snrFromWire(pong.pingSnrQuarterDb);
  if (peer != nullptr) {
    peer->outbound.add(peerRssi, peerSnr, nowMs);
    // RTT on OUR clock: the echoed timestamp is our own send time.
    peer->rtt.add(nowMs - pong.pingTimestampMs);
  }

  bool found = false;
  for (size_t i = 0; i < expectedCount_; ++i) {
    if (expected_[i].peerId == packet.header.senderId) {
      found = true;
      if (!expected_[i].answered) {
        expected_[i].answered = true;
        expected_[i].hasMargin = true;
        expected_[i].marginDb = apc_.marginDb(peerRssi, peerSnr);
      }
    }
  }
  // A peer that wasn't connected when we pinged (e.g. newly discovered) joins the cycle.
  if (!found && expectedCount_ < PeerTable::MAX_PEERS) {
    expected_[expectedCount_++] =
        Expected{packet.header.senderId, true, true, apc_.marginDb(peerRssi, peerSnr)};
  }

  bool allAnswered = true;
  for (size_t i = 0; i < expectedCount_; ++i) allAnswered = allAnswered && expected_[i].answered;
  if (allAnswered) closePingCycle(nowMs);
}

void LinkManager::handleAck(const protocol::Packet& packet, uint32_t nowMs) {
  protocol::AckPayload ack;
  if (!protocol::readAckPayload(packet, ack)) {
    stats_.badPayloads++;
    return;
  }
  stats_.acksReceived++;
  if (ack.ackedSenderId != cfg_.nodeId) {
    stats_.acksForOthers++;
    return;
  }
  // The ACK also reports how the peer heard us: one more outbound-quality sample.
  PeerInfo* peer = peers_.find(packet.header.senderId);
  if (peer != nullptr) {
    peer->outbound.add(static_cast<float>(ack.rxRssiDbm), protocol::snrFromWire(ack.rxSnrQuarterDb), nowMs);
  }
  if (!mac_.onAck(ack.ackedSeq, nowMs, packet.header.senderId)) stats_.acksUnmatched++;
}

void LinkManager::queueAck(const protocol::Packet& packet, const transport::LinkQuality& quality,
                           uint32_t nowMs, uint64_t fireId) {
  protocol::AckPayload a;
  a.ackedSenderId = packet.header.senderId;
  a.ackedSeq = packet.header.seq;
  a.rxRssiDbm = quality.valid ? protocol::rssiToWire(quality.rssiDbm) : 0;
  a.rxSnrQuarterDb = quality.valid ? protocol::snrToWire(quality.snrDb) : 0;
  protocol::Packet ack;
  ack.header.type = protocol::MessageType::Ack;
  protocol::writeAckPayload(a, ack);
  mac_.enqueue(TxClass::Control, ack, nowMs, cfg_.ackTurnaroundMs,
               fireId ? 0 : ackKey(packet.header.seq), nullptr, 0, fireId);
}

void LinkManager::storeText(bool outgoing, uint32_t peerId, uint16_t seq, const uint8_t* data,
                            size_t length, uint32_t nowMs) {
  if (length > protocol::MAX_PAYLOAD) length = protocol::MAX_PAYLOAD;
  const uint32_t count = lastText_.count + 1;
  lastText_ = TextEvent{true, outgoing, peerId, seq, nowMs, count, ""};
  for (size_t i = 0; i < length; ++i) lastText_.text[i] = static_cast<char>(data[i]);
  lastText_.text[length] = 0;
}

SubmitResult LinkManager::sendText(const char* text, size_t length, uint32_t nowMs, bool reliable,
                                   uint32_t ackPeer, uint16_t* handle) {
  if (text == nullptr || length == 0) return SubmitResult::Invalid;
  if (length > protocol::MAX_PAYLOAD) length = protocol::MAX_PAYLOAD;
  protocol::Packet packet;
  packet.header.type = protocol::MessageType::Text;
  packet.header.flags = reliable ? protocol::FLAG_ACK_REQUESTED : 0;
  packet.payloadLength = static_cast<uint8_t>(length);
  for (size_t i = 0; i < length; ++i) packet.payload[i] = static_cast<uint8_t>(text[i]);
  if (mac_.enqueue(TxClass::Text, packet, nowMs, 0, 0, handle, ackPeer) == TxQueue::Admit::Full) {
    stats_.textsRejected++;
    return SubmitResult::QueueFull;
  }
  stats_.textsQueued++;
  storeText(true, 0, 0, packet.payload, length, nowMs);
  return SubmitResult::Queued;
}

void LinkManager::onPacket(const protocol::Packet& packet, const transport::LinkQuality& quality,
                           uint32_t nowMs, uint32_t receiptUncertaintyMs) {
  if (packet.header.type == protocol::MessageType::Polyglot) {
    protocol::lights::Message m;
    if (!lights_ || !protocol::lights::decode(packet, cfg_.nodeId, m)) return;
    peers_.onPacket(packet.header.senderId, packet.header.type, packet.header.seq, quality.rssiDbm,
                    quality.snrDb, quality.valid, nowMs);
    lastRx_ = LinkEvent{true, packet.header.type, false, packet.header.senderId, packet.header.seq, nowMs};
    if (packet.ackRequested()) {
      if (lights_->onFire(m, nowMs, receiptUncertaintyMs)) queueAck(packet, quality, nowMs, m.id);
    } else {
      lights_->onResult(m, nowMs);
    }
    return;
  }
  peers_.onPacket(packet.header.senderId, packet.header.type, packet.header.seq, quality.rssiDbm,
                  quality.snrDb, quality.valid, nowMs);
  lastRx_ = LinkEvent{true, packet.header.type, false, packet.header.senderId, packet.header.seq, nowMs};

  if (packet.ackRequested()) queueAck(packet, quality, nowMs);

  switch (packet.header.type) {
    case protocol::MessageType::Polyglot: break;
    case protocol::MessageType::Ping: handlePing(packet, quality, nowMs); break;
    case protocol::MessageType::Pong: handlePong(packet, nowMs); break;
    case protocol::MessageType::Ack:  handleAck(packet, nowMs); break;
    case protocol::MessageType::Text:
      stats_.textsReceived++;
      storeText(false, packet.header.senderId, packet.header.seq, packet.payload, packet.payloadLength, nowMs);
      break;
  }
}

void LinkManager::onDuplicate(const protocol::Packet& packet, const transport::LinkQuality& quality,
                              uint32_t nowMs) {
  if (packet.header.type == protocol::MessageType::Polyglot) {
    onPacket(packet, quality, nowMs);
    return;
  }
  if (!packet.ackRequested()) return;
  // The sender re-sent because our ACK was lost (or late): ACK again, deliver nothing.
  stats_.duplicatesSuppressed++;
  queueAck(packet, quality, nowMs);
}

}  // namespace drivelink::link
