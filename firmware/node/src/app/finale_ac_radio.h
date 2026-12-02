// Point-to-point AC command exchange. Built independently of the lights store.
#pragma once
#if defined(POLYGLOT_AC_REMOTE)
#include <array>
#include "app/finale_ac_repeat_settings.h"
#include "link/link_manager.h"
#include "link/receive_pipeline.h"

namespace finale {
// Which board sends repeat settings over LoRa, and which one emits them.
#ifdef POLYGLOT_AC_WIRED
constexpr char REPEAT_SENDER = 'A', REPEAT_RECEIVER = 'B';
#else
constexpr char REPEAT_SENDER = 'B', REPEAT_RECEIVER = 'A';
#endif
constexpr int AC_OFF = 0, AC_ON = 1, AC_UP = 31, AC_DOWN = 32, AC_STATUS = 33;

class AcRadioServices {
 public:
  virtual ~AcRadioServices() = default;
  virtual bool startIr(int command) = 0;
  // 0 pending, 1 completed, -1 IR error, -2 needs absolute setpoint, -3 at limit.
  virtual int pollIr(int& setpoint) = 0;
  virtual int currentSetpoint() const = 0;  // -1 off, 0 unknown, otherwise 17..30
};

class AcPacketSink {
 public:
  virtual ~AcPacketSink() = default;
  virtual void queue(const drivelink::protocol::Packet& packet, uint32_t now) = 0;
};

class AcExchange {
 public:
  using Nonce = std::array<uint8_t,12>;
  AcExchange(uint32_t nodeId, AcRadioServices& services, AcPacketSink& sink);
  bool begin(const char* hexKey, const Nonce& bootRandom);
  bool submit(int command, uint32_t now);
  void receive(const drivelink::protocol::Packet& packet, uint32_t now);
  void tick(uint32_t now);
  bool busy() const;
  const char* status() const { return status_; }
  int setpoint() const { return point_; }

 private:
  enum class Phase { Idle, AwaitChallenge, AwaitResult, Offered, Executing, Cached };
  enum class Kind : uint8_t { Request=1, Challenge, Commit, Sent, Status, NeedSet, Limit, Busy, Error };
  uint32_t self_, peer_;
  AcRadioServices& services_;
  AcPacketSink& sink_;
  std::array<uint8_t,32> key_{};
  Nonce serial_{}, request_{}, challenge_{};
  uint32_t since_ = 0, lastSend_ = 0;
  bool enabled_ = false, isA_ = false;
  Phase phase_ = Phase::Idle;
  uint8_t command_ = 0;
  Kind result_ = Kind::Error;
  const char* status_ = "NOT READY";
  int point_ = 0;

  Nonce nextNonce();
  void send(Kind kind, uint32_t now);
  void finish(Kind kind, int setpoint, uint32_t now);
  bool tag(const uint8_t* data, uint32_t from, uint32_t to, uint8_t* digest) const;
};

// B sends the fixed repeat request over reliable TEXT. A times the infrared
// transmissions locally between requests.
class CoolRepeat {
 public:
  CoolRepeat(uint32_t nodeId, drivelink::link::LinkManager& link);
  bool start(uint32_t now, AcRepeatSettings settings = {});
  void stop();
  void tick(uint32_t now);
  void observe(const drivelink::protocol::Packet& packet, uint32_t receivedAt);
  bool takeIrSlot(uint32_t now);
  void cancelIr() { irWindow_ = false; }
  bool active() const { return active_; }
  uint32_t received() const { return received_; }
  int temperature() const { return settings_.temperature; }
  uint32_t acknowledged() const;
 private:
  drivelink::link::LinkManager& link_;
  uint32_t self_, next_ = 0, received_ = 0, ackBase_ = 0;
  uint16_t handle_ = 0;
  AcRepeatSettings settings_{};
  uint32_t stoppedAcks_ = 0;
  bool stopPending_ = false;
  bool active_ = false, irWindow_ = false;
  uint32_t lastRequestMs_ = 0, lastIrMs_ = 0;
};

// Same pump for the ESP32 and the host's half-duplex medium.
template<class Clock>
void pumpAcRadio(drivelink::transport::Transport& transport, drivelink::link::ReceivePipeline& receive,
                 drivelink::link::LinkManager& link, AcExchange& exchange, Clock nowMs, CoolRepeat* repeat = nullptr) {
  drivelink::transport::RxFrame rx;
  for (unsigned i = 0; i < 4 && transport.receive(rx); ++i) {
    drivelink::protocol::Packet packet{};
    const auto verdict = receive.process(rx.data, rx.length, rx.receivedAtMs, packet);
    if (verdict.decodeResult != drivelink::protocol::DecodeResult::Ok) continue;
    if (packet.header.type == drivelink::protocol::MessageType::Polyglot) {
      // The stock receive pipeline handles light messages. This image owns all
      // Polyglot packets, which go through its role, HMAC and challenge checks.
      const uint32_t now = nowMs();
      if (rx.receiptUncertaintyMs < 1000 && now - rx.receivedAtMs < 1000)
        exchange.receive(packet, now);
    } else if (verdict.outcome == drivelink::link::RxOutcome::Accepted) {
      if (repeat && verdict.seqVerdict != drivelink::link::SeqVerdict::Late)
        repeat->observe(packet, rx.receivedAtMs);
      link.onPacket(packet, rx.quality, rx.receivedAtMs, rx.receiptUncertaintyMs);
    } else if (verdict.outcome == drivelink::link::RxOutcome::Rejected && verdict.seqVerdict == drivelink::link::SeqVerdict::Duplicate) {
      link.onDuplicate(packet, rx.quality, rx.receivedAtMs);
    }
  }
  exchange.tick(nowMs());
  if (repeat) repeat->tick(nowMs());
  link.tick(nowMs());
}
}  // namespace finale

#ifdef ARDUINO
#include "transport/lora_transport.h"

namespace finale {
class AcRadio final : private AcPacketSink {
 public:
  AcRadio(uint32_t nodeId, AcRadioServices& services);
  bool begin();  // call once, before Wi-Fi/BLE is initialized
  void tick();
  bool ready() const { return ready_; }
  bool busy() const { return exchange_.busy(); }
  bool submit(int command);
  // Airtime used in the last hour, and the limit at which the MAC holds frames back.
  uint32_t dutyPpm();
  static uint32_t dutyLimitPpm();
  CoolRepeat& textRepeat() { return repeat_; }
  const CoolRepeat& textRepeat() const { return repeat_; }
  const char* status() const { return ready_ ? exchange_.status() : "NOT READY"; }
#ifdef POLYGLOT_IR_BRIDGE
  // Reliable TEXT from A to B (Wormhole IR bridge), at most MAX_PAYLOAD bytes.
  bool sendBridgeText(const char* text);
#endif
#ifdef POLYGLOT_BLE_NOTIFY
  // Last packet from the other board. False until it has been heard.
  bool linkStatus(int& rssi, int& snr, bool& up);
#endif
  int setpoint() const { return exchange_.setpoint(); }

 private:
  void queue(const drivelink::protocol::Packet& packet, uint32_t now) override;
  drivelink::transport::LoraTransport transport_;
  drivelink::link::DutyCycleLimiter duty_;
  drivelink::link::PowerControl power_;
  drivelink::link::PeerTable peers_;
  drivelink::link::ReceivePipeline receive_;
  drivelink::link::LinkManager link_;
  AcExchange exchange_;
  CoolRepeat repeat_;
  bool ready_ = false;
};
}  // namespace finale
#endif
#endif
