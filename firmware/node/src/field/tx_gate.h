// Runtime transmit gate for the field-test firmware. Wraps any Transport and refuses
// startSend() until arm() is called. It sits IN FRONT of the existing RF_TX_ENABLED
// compile-time gate and cannot override it: an armed gate on a build with RF_TX_ENABLED=false
// still transmits nothing, because the wrapped transport refuses too.
//
// A fresh gate is always disarmed, so a board that resets (power glitch, brown-out) comes
// back silent. Receive and channel checks pass straight through.
#pragma once

#include "transport/transport.h"

namespace drivelink::field {

class TxGate : public transport::Transport {
 public:
  explicit TxGate(transport::Transport& inner) : inner_(inner) {}

  void arm() { armed_ = true; }
  void disarm() { armed_ = false; }
  bool armed() const { return armed_; }
  uint32_t blockedCount() const { return blocked_; }

  transport::Status begin() override { return inner_.begin(); }
  const char* name() const override { return inner_.name(); }
  size_t maxFrameSize() const override { return inner_.maxFrameSize(); }

  transport::Status startSend(const uint8_t* data, size_t length) override {
    if (!armed_) {
      blocked_++;
      return transport::Status::TxDisabled;
    }
    return inner_.startSend(data, length);
  }
  transport::TxProgress pollSend() override { return inner_.pollSend(); }
  bool receive(transport::RxFrame& out) override { return inner_.receive(out); }
  transport::Status startChannelCheck() override { return inner_.startChannelCheck(); }
  transport::ChannelState pollChannelCheck() override { return inner_.pollChannelCheck(); }
  uint32_t airtimeUs(size_t length) const override { return inner_.airtimeUs(length); }
  bool setTxPowerDbm(int8_t dbm) override { return inner_.setTxPowerDbm(dbm); }

 private:
  transport::Transport& inner_;
  bool armed_ = false;
  uint32_t blocked_ = 0;
};

}  // namespace drivelink::field
