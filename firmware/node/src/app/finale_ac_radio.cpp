#include "finale_ac_radio.h"

#if defined(POLYGLOT_AC_REMOTE)
#include <algorithm>
#include <cstring>
#include "protocol/polyglot_payload.h"
#if defined(POLYGLOT_IR_BRIDGE) && defined(ARDUINO)
#include "app/finale_ir_bridge.h"
#endif
#if defined(POLYGLOT_BLE_NOTIFY) && defined(ARDUINO)
#include "app/finale_ble_notify.h"
#endif
#ifdef ARDUINO
#include <Arduino.h>
#include <bootloader_random.h>
#include <esp_random.h>
#include <mbedtls/md.h>
#include "config/link_config.h"
#include "config/radio_config.h"
#else
#include <openssl/hmac.h>
#endif

namespace finale {
using drivelink::protocol::Packet;
using drivelink::protocol::MessageType;

namespace {
constexpr unsigned BODY = 30, TAG = 16;
static_assert(BODY + TAG <= drivelink::protocol::MAX_PAYLOAD);
constexpr uint32_t RETRY_MS = 700, A_TIMEOUT_MS = 6500, B_OFFER_MS = 3200;
bool temperature(int n) { return n >= 17 && n <= 30; }
bool validCommand(int n) {
  return n == AC_OFF || n == AC_ON || temperature(n) || n == AC_UP || n == AC_DOWN || n == AC_STATUS;
}
bool validCompletion(int command, int point) {
  if (command == AC_OFF) return point == -1;
  if (temperature(command)) return point == command;
  return command != AC_STATUS && temperature(point);
}
int nibble(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}
void putId(uint8_t* out, uint32_t id) {
  for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(id >> (24 - i*8));
}
}  // namespace

AcExchange::AcExchange(uint32_t id, AcRadioServices& services, AcPacketSink& sink)
    : self_(id), peer_(0), services_(services), sink_(sink) {
  using drivelink::protocol::lights::enrolled;
  isA_ = id != 0 && id == enrolled('A');
  if (id && (isA_ || id == enrolled('B'))) peer_ = enrolled(isA_ ? 'B' : 'A');
}

bool AcExchange::begin(const char* hexKey, const Nonce& bootRandom) {
  if (enabled_ || !peer_ || !hexKey || std::strlen(hexKey) != 2*key_.size() || bootRandom == Nonce{})
    return false;
  for (size_t i = 0; i < key_.size(); ++i) {
    const int hi = nibble(hexKey[2*i]), lo = nibble(hexKey[2*i+1]);
    if (hi < 0 || lo < 0) return false;
    key_[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  if (std::all_of(key_.begin(), key_.end(), [](uint8_t b) { return !b; })) return false;
  serial_ = bootRandom;
  enabled_ = true;
  status_ = "READY";
  return true;
}

AcExchange::Nonce AcExchange::nextNonce() {
  for (size_t i = serial_.size(); i > 0; --i)
    if (++serial_[i-1] != 0) break;
  if (serial_ == Nonce{}) ++serial_.back();
  return serial_;
}

bool AcExchange::tag(const uint8_t* body, uint32_t from, uint32_t to, uint8_t* digest) const {
  uint8_t data[8 + BODY];
  putId(data, from);
  putId(data + 4, to);
  std::memcpy(data + 8, body, BODY);
#ifdef ARDUINO
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return md && mbedtls_md_hmac(md, key_.data(), key_.size(), data, sizeof(data), digest) == 0;
#else
  unsigned length = 0;
  return HMAC(EVP_sha256(), key_.data(), key_.size(), data, sizeof(data), digest, &length) && length == 32;
#endif
}

void AcExchange::send(Kind kind, uint32_t now) {
  Packet p{};
  p.header.type = MessageType::Polyglot;
  p.header.senderId = self_;  // MAC replaces this with its own enrolled identity on transmission.
  p.payloadLength = BODY + TAG;
  auto* b = p.payload;
  b[0] = 'A'; b[1] = 'C'; b[2] = 2; b[3] = static_cast<uint8_t>(kind);
  b[4] = command_;
  b[5] = kind >= Kind::Sent ? static_cast<uint8_t>(point_) : 0;
  std::copy(request_.begin(), request_.end(), b + 6);
  std::copy(challenge_.begin(), challenge_.end(), b + 18);
  uint8_t digest[32];
  if (tag(b, self_, peer_, digest)) {
    std::copy_n(digest, TAG, b + BODY);
    sink_.queue(p, now);
  }
  lastSend_ = now;
}

bool AcExchange::busy() const {
  return phase_ != Phase::Idle && phase_ != Phase::Cached;
}

bool AcExchange::submit(int command, uint32_t now) {
  if (!enabled_ || !isA_ || busy() || !validCommand(command)) return false;
  request_ = nextNonce();
  challenge_ = {};
  command_ = static_cast<uint8_t>(command);
  phase_ = Phase::AwaitChallenge;
  status_ = "WAITING";
  since_ = now;
  send(Kind::Request, now);
  return true;
}

void AcExchange::finish(Kind kind, int setpoint, uint32_t now) {
  const char* state = "IR ERROR";
  switch (kind) {
    case Kind::Sent: state = "IR SENT"; break;
    case Kind::Status: state = "STATUS"; break;
    case Kind::NeedSet: state = "NEED SET"; break;
    case Kind::Limit: state = "LIMIT"; break;
    case Kind::Busy: state = "BUSY"; break;
    default: break;
  }
  point_ = (temperature(setpoint) || setpoint == -1) ? setpoint : 0;
  result_ = kind;
  status_ = state;
  phase_ = isA_ ? Phase::Idle : Phase::Cached;
  if (!isA_) send(kind, now);
}

void AcExchange::receive(const Packet& p, uint32_t now) {
  if (!enabled_ || p.header.senderId != peer_ || p.header.type != MessageType::Polyglot ||
      p.header.flags != 0 || p.payloadLength != BODY + TAG) return;
  const auto* b = p.payload;
  if (b[0] != 'A' || b[1] != 'C' || b[2] != 2 || !validCommand(b[4])) return;
  const Kind kind = static_cast<Kind>(b[3]);
  const int point = b[5] == 0xff ? -1 : b[5];
  if (kind < Kind::Request || kind > Kind::Error ||
      (point && (kind < Kind::Sent || (point != -1 && !temperature(point))))) return;
  uint8_t digest[32];
  if (!tag(b, peer_, self_, digest)) return;
  unsigned diff = 0;
  for (unsigned i = 0; i < TAG; ++i) diff |= digest[i] ^ b[BODY+i];
  if (diff) return;

  Nonce request, challenge;
  std::copy_n(b + 6, request.size(), request.begin());
  std::copy_n(b + 18, challenge.size(), challenge.begin());
  if (request == Nonce{} || (kind == Kind::Request) != (challenge == Nonce{})) return;

  if (isA_) {
    if (!busy() || now - since_ >= A_TIMEOUT_MS || request != request_ || b[4] != command_) return;
    if (phase_ == Phase::AwaitChallenge && kind == Kind::Challenge) {
      phase_ = Phase::AwaitResult;
      challenge_ = challenge;
      send(Kind::Commit, now);
    } else if (phase_ == Phase::AwaitResult && challenge == challenge_ && kind >= Kind::Sent) {
      if ((kind == Kind::Sent && !validCompletion(command_, point)) ||
          (kind == Kind::Status && command_ != AC_STATUS)) return;
      finish(kind, point, now);
    }
    return;
  }

  if (phase_ == Phase::Offered && now - since_ >= B_OFFER_MS) phase_ = Phase::Idle;
  if (kind == Kind::Request) {
    if (phase_ == Phase::Executing) return;
    // Locally generated nonces advance monotonically from a fresh random base.
    // Within the same high 64 bits, an earlier request cannot displace a newer
    // result or offer. Across a reboot the B challenge still binds every commit.
    if (std::equal(request.begin(), request.begin()+8, request_.begin()) && request < request_) return;
    if (phase_ == Phase::Cached && request == request_ && b[4] == command_) {
      send(result_, now);  // a delayed first-leg retry cannot discard a completed receipt
      return;
    }
    if (phase_ == Phase::Offered) {
      if (request == request_ && b[4] == command_) send(Kind::Challenge, now);
      return;
    }
    // A replayed request can only elicit a fresh B challenge. An earlier commit
    // cannot authorize that challenge, including across a B reboot.
    request_ = request;
    command_ = b[4];
    challenge_ = nextNonce();
    since_ = now;
    phase_ = Phase::Offered;
    send(Kind::Challenge, now);
    return;
  }
  if (kind != Kind::Commit || request != request_ || challenge != challenge_ || b[4] != command_) return;
  if (phase_ == Phase::Cached) {
    send(result_, now);
  } else if (phase_ == Phase::Offered) {
    phase_ = Phase::Executing;  // consume the ticket before invoking the physical operation
    if (command_ == AC_STATUS) finish(Kind::Status, services_.currentSetpoint(), now);
    else if (!services_.startIr(command_)) finish(Kind::Busy, services_.currentSetpoint(), now);
  }
}

void AcExchange::tick(uint32_t now) {
  if (isA_ && busy()) {
    if (now - since_ >= A_TIMEOUT_MS) {
      if (phase_ == Phase::AwaitResult && command_ != AC_STATUS) point_ = 0;
      phase_ = Phase::Idle;
      status_ = "TIMEOUT";
    } else if (now - lastSend_ >= RETRY_MS) {
      send(phase_ == Phase::AwaitChallenge ? Kind::Request : Kind::Commit, now);
    }
  } else if (phase_ == Phase::Executing) {
    int point = 0;
    const int result = services_.pollIr(point);
    if (!result) return;
    const Kind kind = result == 1 && validCompletion(command_, point) ? Kind::Sent :
                      result == -2 ? Kind::NeedSet : result == -3 ? Kind::Limit : Kind::Error;
    finish(kind, point, now);
  } else if (phase_ == Phase::Offered && now - since_ >= B_OFFER_MS) {
    phase_ = Phase::Idle;
  }
}

namespace {
constexpr char stopMessage[] = "COOL STOP";
constexpr uint32_t radioGraceMs = 2000;
static_assert(AcRepeatSettings::wireCapacity <= drivelink::protocol::MAX_PAYLOAD);
using drivelink::protocol::lights::enrolled;
}

CoolRepeat::CoolRepeat(uint32_t id, drivelink::link::LinkManager& link)
    : link_(link), self_(id) {}

bool CoolRepeat::start(uint32_t now, AcRepeatSettings settings) {
  if (self_ != enrolled(REPEAT_SENDER) || !settings.valid()) return false;
  if (active_ && settings_ == settings) return true;
  if (handle_) link_.cancelText(handle_);
  handle_ = 0;
  settings_ = settings;
  active_ = true;
  stopPending_ = false;
  next_ = now;
  ackBase_ = link_.stats().textsDelivered;
  return true;
}

void CoolRepeat::stop() {
  if (!active_) return;
  stoppedAcks_ = acknowledged();
  if (handle_) link_.cancelText(handle_);
  handle_ = 0;
  active_ = false;
  stopPending_ = true;
}

uint32_t CoolRepeat::acknowledged() const {
  return active_ ? link_.stats().textsDelivered - ackBase_ : stoppedAcks_;
}

void CoolRepeat::tick(uint32_t now) {
  if (stopPending_) {
    if (link_.sendText(stopMessage, sizeof(stopMessage)-1, now, true, enrolled(REPEAT_RECEIVER), &handle_) ==
        drivelink::link::SubmitResult::Queued) stopPending_ = false;
    return;
  }
  if (!active_ || static_cast<int32_t>(now - next_) < 0 ||
      (handle_ && link_.mac().outstanding(handle_))) return;
  char message[AcRepeatSettings::wireCapacity];
  if (settings_ == AcRepeatSettings{}) std::strcpy(message, "COOL 24");
  else settings_.format(message);
  handle_ = 0;
  link_.sendText(message, std::strlen(message), now, true, enrolled(REPEAT_RECEIVER), &handle_);
  next_ = now + settings_.radioIntervalMs;
}

void CoolRepeat::observe(const Packet& packet, uint32_t receivedAt) {
#if defined(POLYGLOT_BLE_NOTIFY) && defined(ARDUINO)
  if (packet.header.type == MessageType::Text) ble_notify::sendText(packet.payload, packet.payloadLength);
#endif
#if defined(POLYGLOT_IR_BRIDGE) && defined(ARDUINO)
  // Wormhole IR bridge: "IR <PROTO> <0xHEX> <bits>" from A is replayed on this board's LED.
  if (self_ == enrolled(REPEAT_RECEIVER) && packet.header.senderId == enrolled(REPEAT_SENDER) &&
      packet.header.type == MessageType::Text && packet.payloadLength > 3 &&
      !std::memcmp(packet.payload, "IR ", 3)) {
    ir_bridge::queueRemote(reinterpret_cast<const char*>(packet.payload) + 3, packet.payloadLength - 3);
    return;
  }
#endif
  if (self_ != enrolled(REPEAT_RECEIVER) || packet.header.senderId != enrolled(REPEAT_SENDER) ||
      packet.header.type != MessageType::Text || !packet.ackRequested() ||
      packet.payloadLength >= AcRepeatSettings::wireCapacity ||
      std::memchr(packet.payload, 0, packet.payloadLength)) return;
  char message[AcRepeatSettings::wireCapacity]{};
  std::memcpy(message, packet.payload, packet.payloadLength);
  if (!std::strcmp(message, stopMessage)) { cancelIr(); return; }
  AcRepeatSettings incoming;
  if (!AcRepeatSettings::parse(message, incoming)) return;
  ++received_;
  if (!irWindow_ || !(settings_ == incoming)) lastIrMs_ = receivedAt - incoming.irIntervalMs;
  settings_ = incoming;
  irWindow_ = true;
  lastRequestMs_ = receivedAt;
}

bool CoolRepeat::takeIrSlot(uint32_t now) {
  if (!irWindow_) return false;
  if (now - lastRequestMs_ >= settings_.radioIntervalMs + radioGraceMs) {
    cancelIr();
    return false;
  }
  if (now - lastIrMs_ < settings_.irIntervalMs) return false;
  lastIrMs_ = now;
  return true;
}

#ifdef ARDUINO
#ifndef POLYGLOT_AC_PAIR_KEY_HEX
#define POLYGLOT_AC_PAIR_KEY_HEX ""
#endif
using namespace drivelink;
namespace rc = radio_config;
namespace lc = link_config;

AcRadio::AcRadio(uint32_t id, AcRadioServices& services)
    : duty_(rc::DUTY_CYCLE_WINDOW_MS, rc::DUTY_CYCLE_ENFORCED_PERMILLE),
      power_({rc::TX_POWER_MIN_DBM, rc::TX_POWER_MAX_DBM, rc::TX_POWER_INITIAL_DBM,
              rc::APC_TARGET_MARGIN_DB, rc::APC_HYSTERESIS_DB, rc::APC_MAX_STEP_DB,
              rc::APC_SNR_REQUIRED_DB, rc::APC_SENSITIVITY_DBM, rc::APC_MISSES_BEFORE_STEP_UP}),
      peers_(lc::LINK_TIMEOUT_MS, lc::PEER_FORGET_MS), receive_(id),
      link_({id, rc::PING_INTERVAL_MS, rc::PING_JITTER_MS, lc::PONG_TIMEOUT_MS,
             lc::PONG_DELAY_MIN_MS, lc::PONG_DELAY_MAX_MS, lc::ACK_TURNAROUND_MS},
            link::defaultMacConfig(id), transport_, duty_, power_, peers_, &esp_random),
      exchange_(id, services, *this), repeat_(id, link_) {}

bool AcRadio::begin() {
  if (ready_) return true;
  AcExchange::Nonce seed;
  bootloader_random_enable();
  esp_fill_random(seed.data(), seed.size());
  bootloader_random_disable();
  if (!exchange_.begin(POLYGLOT_AC_PAIR_KEY_HEX, seed) ||
      transport_.begin() != transport::Status::Ok) return false;
  link_.begin(millis());
  ready_ = true;
  return true;
}

uint32_t AcRadio::dutyPpm() { return duty_.usedPpm(millis()); }
uint32_t AcRadio::dutyLimitPpm() { return rc::DUTY_CYCLE_ENFORCED_PERMILLE * 1000u; }

void AcRadio::queue(const Packet& packet, uint32_t now) { link_.queueAc(packet, now); }

bool AcRadio::submit(int command) { return ready_ && exchange_.submit(command, millis()); }

#ifdef POLYGLOT_IR_BRIDGE
bool AcRadio::sendBridgeText(const char* text) {
  const size_t length = std::strlen(text);
  if (!ready_ || length > protocol::MAX_PAYLOAD) return false;
  return link_.sendText(text, length, millis(), true, protocol::lights::enrolled(REPEAT_RECEIVER)) ==
         link::SubmitResult::Queued;
}
#endif
#if defined(POLYGLOT_BLE_NOTIFY)
bool AcRadio::linkStatus(int& rssi, int& snr, bool& up) {
  using protocol::lights::enrolled;
  const uint32_t peer = link_.nodeId() == enrolled('A') ? enrolled('B') : enrolled('A');
  const auto* info = peers_.find(peer);
  if (!info || !info->lastHeardMs) return false;
  rssi = static_cast<int>(info->inbound.rssiLastDbm);
  snr = static_cast<int>(info->inbound.snrLastDb);
  up = peers_.isConnected(*info, millis());
  return true;
}
#endif

void AcRadio::tick() {
  if (!ready_) return;
  pumpAcRadio(transport_, receive_, link_, exchange_, millis, &repeat_);
}
#endif  // ARDUINO
}  // namespace finale
#endif  // POLYGLOT_AC_REMOTE
