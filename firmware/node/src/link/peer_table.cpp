#include "peer_table.h"

namespace drivelink::link {

namespace {
constexpr float EWMA_ALPHA = 0.25f;
}

const char* linkStateName(LinkState s) {
  switch (s) {
    case LinkState::NoPeers:   return "NO_PEERS";
    case LinkState::Connected: return "CONNECTED";
    case LinkState::Lost:      return "LOST";
  }
  return "?";
}

void DirectionalQuality::add(float rssiDbm, float snrDb, uint32_t nowMs) {
  rssiLastDbm = rssiDbm;
  snrLastDb = snrDb;
  if (!valid) {
    rssiAvgDbm = rssiDbm;
    snrAvgDb = snrDb;
    valid = true;
  } else {
    rssiAvgDbm += EWMA_ALPHA * (rssiDbm - rssiAvgDbm);
    snrAvgDb += EWMA_ALPHA * (snrDb - snrAvgDb);
  }
  updatedAtMs = nowMs;
}

void RttStats::add(uint32_t rttMs) {
  lastMs = rttMs;
  if (!valid) {
    minMs = maxMs = rttMs;
    avgMs = static_cast<float>(rttMs);
    valid = true;
  } else {
    if (rttMs < minMs) minMs = rttMs;
    if (rttMs > maxMs) maxMs = rttMs;
    avgMs += EWMA_ALPHA * (static_cast<float>(rttMs) - avgMs);
  }
  samples++;
}

void PeerInfo::recordPingOutcome(bool answered) {
  pingsExpected++;
  if (answered) {
    pongsMatched++;
  } else {
    pongTimeouts++;
  }
  pdrHistory = static_cast<uint16_t>((pdrHistory << 1) | (answered ? 1u : 0u));
  if (pdrSamples < PeerTable::PDR_WINDOW) pdrSamples++;
}

uint8_t PeerInfo::pdrPercent() const {
  if (pdrSamples == 0) return 0;
  unsigned answered = 0;
  for (uint8_t i = 0; i < pdrSamples; ++i) answered += (pdrHistory >> i) & 1u;
  return static_cast<uint8_t>((answered * 100u + pdrSamples / 2) / pdrSamples);
}

PeerInfo* PeerTable::find(uint32_t id) {
  for (PeerInfo& p : peers_) {
    if (p.used && p.id == id) return &p;
  }
  return nullptr;
}

PeerInfo& PeerTable::onPacket(uint32_t id, protocol::MessageType type, uint16_t seq, float rssiDbm,
                              float snrDb, bool qualityValid, uint32_t nowMs) {
  PeerInfo* p = find(id);
  if (p == nullptr) {
    PeerInfo* slot = nullptr;
    for (PeerInfo& candidate : peers_) {
      if (!candidate.used) {
        slot = &candidate;
        break;
      }
      if (slot == nullptr || (nowMs - candidate.lastHeardMs) > (nowMs - slot->lastHeardMs)) {
        slot = &candidate;
      }
    }
    *slot = PeerInfo{};
    slot->used = true;
    slot->id = id;
    slot->firstHeardMs = nowMs;
    p = slot;
  }
  p->lastHeardMs = nowMs;
  p->packetsReceived++;
  p->lastType = type;
  p->lastSeq = seq;
  if (qualityValid) p->inbound.add(rssiDbm, snrDb, nowMs);
  return *p;
}

bool PeerTable::isConnected(const PeerInfo& p, uint32_t nowMs) const {
  return p.used && (nowMs - p.lastHeardMs) <= linkTimeoutMs_;
}

size_t PeerTable::connectedCount(uint32_t nowMs) const {
  size_t n = 0;
  for (const PeerInfo& p : peers_) {
    if (isConnected(p, nowMs)) n++;
  }
  return n;
}

LinkState PeerTable::overall(uint32_t nowMs) const {
  bool any = false;
  for (const PeerInfo& p : peers_) {
    if (!p.used) continue;
    any = true;
    if (isConnected(p, nowMs)) return LinkState::Connected;
  }
  return any ? LinkState::Lost : LinkState::NoPeers;
}

const PeerInfo* PeerTable::mostRecent() const {
  const PeerInfo* best = nullptr;
  for (const PeerInfo& p : peers_) {
    if (!p.used) continue;
    // "Most recent" relative to the newest entry: compare ages from the latest lastHeard.
    if (best == nullptr || static_cast<int32_t>(p.lastHeardMs - best->lastHeardMs) > 0) best = &p;
  }
  return best;
}

void PeerTable::expire(uint32_t nowMs) {
  for (PeerInfo& p : peers_) {
    if (p.used && (nowMs - p.lastHeardMs) > forgetAfterMs_) p = PeerInfo{};
  }
}

}  // namespace drivelink::link
