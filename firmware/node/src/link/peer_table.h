// Peer table: what this node knows about each neighbour, and the link-quality figures
// derived from it. Pure C++, time passed in.
//
// Quality is tracked in BOTH directions:
//   inbound  - how WE hear the peer (RSSI/SNR of any packet we accept from it)
//   outbound - how the PEER hears us (RSSI/SNR it reports in PONGs answering our PINGs)
// PDR (packet delivery ratio) is the share of our PINGs this peer answered, over the
// last PDR_WINDOW pings it was expected to answer. It covers the round trip, so a miss
// may be a lost PING or a lost PONG.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "protocol/message_types.h"

namespace drivelink::link {

enum class LinkState : uint8_t {
  NoPeers,    // never heard anyone (or all forgotten)
  Connected,  // at least one peer heard within the link timeout
  Lost,       // peers known, none heard within the link timeout
};
const char* linkStateName(LinkState s);

struct DirectionalQuality {
  bool valid = false;
  float rssiLastDbm = 0.0f;
  float snrLastDb = 0.0f;
  float rssiAvgDbm = 0.0f;  // exponentially weighted moving average
  float snrAvgDb = 0.0f;
  uint32_t updatedAtMs = 0;

  void add(float rssiDbm, float snrDb, uint32_t nowMs);
};

struct RttStats {
  bool valid = false;
  uint32_t lastMs = 0;
  uint32_t minMs = 0;
  uint32_t maxMs = 0;
  float avgMs = 0.0f;  // EWMA
  uint32_t samples = 0;

  void add(uint32_t rttMs);
};

struct PeerInfo {
  bool used = false;
  uint32_t id = 0;
  uint32_t firstHeardMs = 0;
  uint32_t lastHeardMs = 0;
  uint32_t packetsReceived = 0;
  protocol::MessageType lastType = protocol::MessageType::Ping;
  uint16_t lastSeq = 0;

  DirectionalQuality inbound;
  DirectionalQuality outbound;
  RttStats rtt;

  uint32_t pingsExpected = 0;  // our PINGs this peer was expected to answer
  uint32_t pongsMatched = 0;   // ... and did answer in time
  uint32_t pongTimeouts = 0;
  uint16_t pdrHistory = 0;     // bit 0 = most recent expected ping (1 = answered)
  uint8_t pdrSamples = 0;

  void recordPingOutcome(bool answered);
  // Percentage 0..100 over the last min(pdrSamples, PDR_WINDOW) pings. Valid if pdrSamples > 0.
  uint8_t pdrPercent() const;
};

class PeerTable {
 public:
  static constexpr size_t MAX_PEERS = 8;
  static constexpr uint8_t PDR_WINDOW = 16;

  PeerTable(uint32_t linkTimeoutMs, uint32_t forgetAfterMs)
      : linkTimeoutMs_(linkTimeoutMs), forgetAfterMs_(forgetAfterMs) {}

  // Records a packet accepted from `id` and returns its entry (created if new; the
  // least recently heard peer is evicted when the table is full).
  PeerInfo& onPacket(uint32_t id, protocol::MessageType type, uint16_t seq, float rssiDbm,
                     float snrDb, bool qualityValid, uint32_t nowMs);

  PeerInfo* find(uint32_t id);
  bool isConnected(const PeerInfo& p, uint32_t nowMs) const;
  LinkState overall(uint32_t nowMs) const;
  // Most recently heard peer, or nullptr. Used for the one-peer OLED view.
  const PeerInfo* mostRecent() const;
  size_t connectedCount(uint32_t nowMs) const;

  // Forgets peers silent for longer than forgetAfterMs.
  void expire(uint32_t nowMs);

  PeerInfo* begin() { return peers_; }
  PeerInfo* end() { return peers_ + MAX_PEERS; }
  uint32_t linkTimeoutMs() const { return linkTimeoutMs_; }

 private:
  uint32_t linkTimeoutMs_;
  uint32_t forgetAfterMs_;
  PeerInfo peers_[MAX_PEERS];
};

}  // namespace drivelink::link
