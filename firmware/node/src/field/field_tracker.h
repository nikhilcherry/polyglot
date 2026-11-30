// Field-test bookkeeping that is independent of the link layer: sequence-gap loss counting
// for one peer, connection loss/reconnect tracking, and the link-quality label.
// Pure C++, time passed in.
#pragma once

#include <stdint.h>

namespace drivelink::field {

// Counts frames a peer sent that we never heard, from gaps in its sequence numbers.
// The sender numbers every NEW frame (any type) consecutively; retransmissions reuse the
// number. So a gap means a frame none of whose attempts reached us.
// Feed it every ACCEPTED packet from the peer (not duplicates).
class SeqTracker {
 public:
  explicit SeqTracker(uint16_t restartJump) : restartJump_(restartJump) {}

  void onAccepted(uint16_t seq);
  void onDuplicate() { duplicates_++; }

  uint32_t received() const { return received_; }
  uint32_t missing() const { return missing_; }
  uint32_t duplicates() const { return duplicates_; }
  uint32_t restarts() const { return restarts_; }
  // Frames the peer numbered while we were listening: received + missing.
  uint32_t expected() const { return received_ + missing_; }
  // Share of the peer's frames that reached us, 0..100. Valid when expected() > 0.
  bool hasDeliveryPercent() const { return expected() > 0; }
  float deliveryPercent() const;

 private:
  uint16_t restartJump_;
  bool started_ = false;
  uint16_t highest_ = 0;
  uint32_t received_ = 0;
  uint32_t missing_ = 0;
  uint32_t duplicates_ = 0;
  uint32_t restarts_ = 0;
};

// Tracks a connected -> lost -> connected cycle. "Never heard anyone" is not a loss.
class ConnectionTracker {
 public:
  // connected = at least one peer heard within the link timeout.
  void update(bool connected, uint32_t nowMs);

  bool everConnected() const { return everConnected_; }
  uint32_t lossEvents() const { return lossEvents_; }
  uint32_t reconnects() const { return reconnects_; }
  uint32_t completedOutageMs() const { return outageTotalMs_; }
  uint32_t longestOutageMs() const { return outageLongestMs_; }
  // Outage still running (0 if connected or never connected), including completed ones in totalOutageMs().
  uint32_t currentOutageMs(uint32_t nowMs) const;
  uint32_t totalOutageMs(uint32_t nowMs) const { return outageTotalMs_ + currentOutageMs(nowMs); }
  bool inOutage() const { return inOutage_; }

 private:
  bool everConnected_ = false;
  bool inOutage_ = false;
  uint32_t outageStartMs_ = 0;
  uint32_t lossEvents_ = 0;
  uint32_t reconnects_ = 0;
  uint32_t outageTotalMs_ = 0;
  uint32_t outageLongestMs_ = 0;
};

enum class Quality : uint8_t { None, Poor, Marginal, Good, Excellent };
const char* qualityName(Quality q);

struct QualityInput {
  bool connected = false;
  bool hasMargin = false;  // we have an RSSI/SNR sample
  float marginDb = 0.0f;
  bool hasPdr = false;
  uint8_t pdrPercent = 0;
};
// Estimate = the WORSE of the margin class and the delivery class. None when not connected
// or when there is neither a margin nor a PDR to judge by.
Quality estimateQuality(const QualityInput& in);

}  // namespace drivelink::field
