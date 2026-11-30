// Simulated shared LoRa channel for host tests. No hardware, no RF.
//
// Model (1 ms resolution, time driven by the test):
//  - Every frame occupies the channel for its real LoRa airtime (CONFIGURED_MODULATION).
//  - Radios are half-duplex: a radio that transmits during any part of an incoming frame,
//    or is in CAD/TX during the first rxLockMs of it (preamble lock), loses that frame.
//  - Collisions: a frame overlapping any frame from a third radio is lost (no capture effect).
//    With two nodes, every collision is a "simultaneous TX": both frames are lost.
//  - CAD takes cadDurationMs and reports busy only for frames that started at least
//    cadBlindMs before the CAD ended (TX ramp-up and the first preamble symbols), so two
//    radios that check within a few ms of each other both see a free channel, as on hardware.
//  - startSend -> RF on after txStartDelayMs; Done is reported txTailMs after RF off
//    (bench: RadioLib transmit() takes ~7 ms longer than the airtime).
// The medium keeps ground-truth loss counters, which hardware cannot provide.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <deque>
#include <utility>
#include <vector>

#include "protocol/codec.h"
#include "transport/lora_airtime.h"
#include "transport/lora_modulation.h"
#include "transport/transport.h"

namespace sim {

using drivelink::transport::ChannelState;
using drivelink::transport::RxFrame;
using drivelink::transport::Status;
using drivelink::transport::TxProgress;

// Defaults = bench measurements on the Heltec V3 boards (P1.6, see link_config.h).
struct Params {
  uint32_t cadDurationMs = 5;   // 4-symbol CAD at SF7: 4.6 ms avg, 5.2 ms max
  uint32_t cadBlindMs = 2;      // a frame must be on air ~2 symbols before a CAD sees it
  uint32_t txStartDelayMs = 6;  // startSend -> RF on: 6.3 ms (staging 0.9 + SetTx/PA ramp 5.4)
  uint32_t txTailMs = 1;        // RF off -> Done reported (TX_DONE interrupt)
  uint32_t rxLockMs = 6;        // receiver must listen for the first ms of a frame
  bool cadEnabled = true;       // false: channel checks always report Free (plain ALOHA)
  // SX126x CAD exit mode CAD_GOTO_RX: a CAD that detects a frame hands over to RX at once,
  // so the frame it detected may still be received. Its yield on hardware is measured on the
  // bench; the simulation assumes the conservative case (no handover) unless told otherwise.
  bool cadGotoRx = false;
};

struct GroundTruth {
  uint32_t framesOnAir = 0;
  uint32_t receptions = 0;       // (frame, receiver) pairs delivered
  uint32_t lostSimultaneous = 0; // receiver was itself transmitting during the frame
  uint32_t lostOverlap = 0;      // overlapped a third radio's frame
  uint32_t lostDeaf = 0;         // receiver was in CAD/TX when the frame started
  uint32_t lostForced = 0;       // test hook (dropOutgoing / dropNext)
  uint32_t lost() const { return lostSimultaneous + lostOverlap + lostDeaf + lostForced; }
};

constexpr float NOISE_FLOOR_DBM = -117.0f;  // thermal noise in 125 kHz + ~6 dB NF
constexpr float SNR_CEILING_DB = 10.0f;     // LoRa SNR readings saturate around here

class Radio;

class Medium {
 public:
  explicit Medium(Params params = Params()) : p(params) {}

  Params p;
  uint32_t now = 0;
  GroundTruth truth;
  bool trace = false;  // print every lost frame (type byte, timing, cause)

  int attach(Radio* r) {
    radios_.push_back(r);
    return static_cast<int>(radios_.size()) - 1;
  }

  void transmit(int from, uint32_t startMs, uint32_t endMs, const uint8_t* data, size_t len, float powerDbm,
                bool forcedLoss) {
    Frame f;
    f.from = from;
    f.startMs = startMs;
    f.endMs = endMs;
    f.len = len;
    memcpy(f.data, data, len);
    f.powerDbm = powerDbm;
    f.forcedLoss = forcedLoss;
    air_.push_back(f);
    truth.framesOnAir++;
  }

  // True if a frame from another radio is detectable by a CAD over [cadStart, cadEnd).
  bool cadBusy(int me, uint32_t cadStartMs, uint32_t cadEndMs) const {
    for (const Frame& f : air_) {
      if (f.from == me) continue;
      if (f.startMs + p.cadBlindMs < cadEndMs && f.endMs > cadStartMs) return true;
    }
    return false;
  }

  // Resolves every frame that has ended by `nowMs`.
  void step(uint32_t nowMs);

 private:
  struct Frame {
    int from = 0;
    uint32_t startMs = 0;
    uint32_t endMs = 0;
    uint8_t data[drivelink::protocol::MAX_PACKET_SIZE] = {};
    size_t len = 0;
    float powerDbm = 0.0f;
    bool forcedLoss = false;
    bool resolved = false;
  };

  void lost(const Frame& f, int receiver, const char* cause) const {
    if (!trace) return;
    printf("SIM LOSS t=%lu %d->%d type 0x%02X seq %u air %lu..%lu %s\n", static_cast<unsigned long>(now), f.from,
           receiver, f.data[3], static_cast<unsigned>((f.data[9] << 8) | f.data[10]),
           static_cast<unsigned long>(f.startMs), static_cast<unsigned long>(f.endMs), cause);
    for (const Frame& g : air_) {
      if (&g != &f && g.startMs < f.endMs + 200 && g.endMs + 200 > f.startMs) {
        printf("           nearby %d type 0x%02X air %lu..%lu\n", g.from, g.data[3],
               static_cast<unsigned long>(g.startMs), static_cast<unsigned long>(g.endMs));
      }
    }
  }

  std::vector<Radio*> radios_;
  std::vector<Frame> air_;
};

class Radio : public drivelink::transport::Transport {
 public:
  explicit Radio(Medium& medium) : m_(medium) { index_ = m_.attach(this); }

  // ---- test controls & observations ----
  bool txEnabled = true;
  bool dropOutgoing = false;     // every frame we send is lost
  uint32_t dropNextOutgoing = 0; // the next N frames we send are lost
  float pathLossDb = 50.0f;
  int8_t powerDbm = 0;
  int8_t maxPowerSeen = -128;
  uint32_t framesSent = 0;
  uint32_t channelChecks = 0;
  uint32_t channelBusy = 0;
  uint8_t lastSent[drivelink::protocol::MAX_PACKET_SIZE] = {};
  size_t lastSentLen = 0;
  std::deque<RxFrame> inbox;

  int index() const { return index_; }
  bool deafDuring(uint32_t fromMs, uint32_t toMs) const {
    for (const auto& d : deaf_) {
      if (d.first < toMs && d.second > fromMs) return true;
    }
    return false;
  }
  bool transmittingDuring(uint32_t fromMs, uint32_t toMs) const {
    for (const auto& t : tx_) {
      if (t.first < toMs && t.second > fromMs) return true;
    }
    return false;
  }

  void deliver(const uint8_t* data, size_t length, float rssi) {
    RxFrame f;
    memcpy(f.data, data, length);
    f.length = length;
    f.receivedAtMs = m_.now;
    f.quality.valid = true;
    f.quality.rssiDbm = rssi;
    const float snr = rssi - NOISE_FLOOR_DBM;
    f.quality.snrDb = snr > SNR_CEILING_DB ? SNR_CEILING_DB : snr;
    inbox.push_back(f);
  }

  // ---- Transport ----
  Status begin() override { return Status::Ok; }
  const char* name() const override { return "sim"; }
  size_t maxFrameSize() const override { return drivelink::transport::MAX_FRAME_SIZE; }
  uint32_t airtimeUs(size_t n) const override {
    return drivelink::transport::loraAirtimeUs(drivelink::transport::CONFIGURED_MODULATION, n);
  }
  bool setTxPowerDbm(int8_t dbm) override {
    powerDbm = dbm;
    return true;
  }

  Status startChannelCheck() override {
    if (op_ != Op::Rx) return Status::NotReady;
    channelChecks++;
    op_ = Op::Cad;
    opStartMs_ = m_.now;
    opEndMs_ = m_.p.cadEnabled ? m_.now + m_.p.cadDurationMs : m_.now;
    if (m_.p.cadEnabled) deaf_.push_back({opStartMs_, opEndMs_});
    return Status::Ok;
  }

  ChannelState pollChannelCheck() override {
    if (op_ != Op::Cad) return ChannelState::Error;
    if (static_cast<int32_t>(m_.now - opEndMs_) < 0) return ChannelState::Pending;
    op_ = Op::Rx;
    if (!m_.p.cadEnabled) return ChannelState::Free;
    if (m_.cadBusy(index_, opStartMs_, opEndMs_)) {
      channelBusy++;
      if (m_.p.cadGotoRx && !deaf_.empty()) deaf_.pop_back();  // this CAD's period: it received
      return ChannelState::Busy;
    }
    return ChannelState::Free;
  }

  Status startSend(const uint8_t* data, size_t length) override {
    if (!txEnabled) return Status::TxDisabled;
    if (op_ != Op::Rx) return Status::NotReady;
    framesSent++;
    if (powerDbm > maxPowerSeen) maxPowerSeen = powerDbm;
    memcpy(lastSent, data, length);
    lastSentLen = length;
    const uint32_t start = m_.now + m_.p.txStartDelayMs;
    const uint32_t end = start + (airtimeUs(length) + 999) / 1000;
    bool forced = dropOutgoing;
    if (dropNextOutgoing > 0) {
      dropNextOutgoing--;
      forced = true;
    }
    m_.transmit(index_, start, end, data, length, powerDbm, forced);
    deaf_.push_back({m_.now, end});
    tx_.push_back({start, end});
    op_ = Op::Tx;
    opEndMs_ = end + m_.p.txTailMs;
    prune();
    return Status::Ok;
  }

  TxProgress pollSend() override {
    if (op_ != Op::Tx) return TxProgress::Idle;
    if (static_cast<int32_t>(m_.now - opEndMs_) < 0) return TxProgress::InProgress;
    op_ = Op::Rx;
    return TxProgress::Done;
  }

  bool receive(RxFrame& out) override {
    if (inbox.empty()) return false;
    out = inbox.front();
    inbox.pop_front();
    return true;
  }

 private:
  enum class Op { Rx, Cad, Tx };

  void prune() {
    const uint32_t horizon = m_.now > 5000 ? m_.now - 5000 : 0;
    while (!deaf_.empty() && deaf_.front().second < horizon) deaf_.pop_front();
    while (!tx_.empty() && tx_.front().second < horizon) tx_.pop_front();
  }

  Medium& m_;
  int index_ = 0;
  Op op_ = Op::Rx;
  uint32_t opStartMs_ = 0;
  uint32_t opEndMs_ = 0;
  std::deque<std::pair<uint32_t, uint32_t>> deaf_;  // CAD and TX periods
  std::deque<std::pair<uint32_t, uint32_t>> tx_;    // RF-on periods
};

inline void Medium::step(uint32_t nowMs) {
  now = nowMs;
  for (Frame& f : air_) {
    if (f.resolved || static_cast<int32_t>(nowMs - f.endMs) < 0) continue;
    f.resolved = true;
    for (Radio* r : radios_) {
      if (r->index() == f.from) continue;
      if (f.forcedLoss) {
        truth.lostForced++;
        lost(f, r->index(), "lostForced");
        continue;
      }
      if (r->transmittingDuring(f.startMs, f.endMs)) {
        truth.lostSimultaneous++;
        lost(f, r->index(), "lostSimultaneous");
        continue;
      }
      bool overlap = false;
      for (const Frame& g : air_) {
        if (&g == &f || g.from == f.from || g.from == r->index()) continue;
        if (g.startMs < f.endMs && g.endMs > f.startMs) overlap = true;
      }
      if (overlap) {
        truth.lostOverlap++;
        lost(f, r->index(), "lostOverlap");
        continue;
      }
      if (r->deafDuring(f.startMs, f.startMs + p.rxLockMs)) {
        truth.lostDeaf++;
        lost(f, r->index(), "lostDeaf");
        continue;
      }
      truth.receptions++;
      r->deliver(f.data, f.len, f.powerDbm - r->pathLossDb);
    }
  }
  // Forget frames that can no longer overlap anything new.
  while (!air_.empty() && air_.front().resolved && air_.front().endMs + 5000 < nowMs) {
    air_.erase(air_.begin());
  }
}

}  // namespace sim
