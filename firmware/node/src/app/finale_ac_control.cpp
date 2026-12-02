#if defined(POLYGLOT_AC_REMOTE) && defined(ARDUINO)
#include "app/finale_ac_control.h"
#ifdef POLYGLOT_AC_WIRED
#include "app/finale_ir_probe.h"
#include "hardware/board_config.h"
#ifdef POLYGLOT_IR_BRIDGE
#include "app/finale_ir_bridge.h"
#include "protocol/codec.h"
#endif
#ifdef POLYGLOT_BLE_NOTIFY
#include "app/finale_ble_notify.h"
#include "protocol/codec.h"
#endif
#else
#include "app/finale_ac_ble.h"
#endif
#include <cstdio>
#include <cstring>

namespace finale {
using polyglot::ac_sender::Command;
using polyglot::ac_sender::Result;
namespace {
void formatReply(char* out, size_t size, const char* status, int point) {
  if (point == -1 && (!strcmp(status, "IR SENT") || !strcmp(status, "STATUS")))
    snprintf(out, size, "%s OFF", status);
  else if (point >= 17 && point <= 30 &&
      (!strcmp(status, "IR SENT") || !strcmp(status, "STATUS") || !strcmp(status, "LIMIT")))
    snprintf(out, size, "%s %dC", status, point);
  else if (!strcmp(status, "STATUS")) snprintf(out, size, "STATUS UNKNOWN");
  else snprintf(out, size, "%s", status);
}
int parseCommand(const char* text) {
  if (!strcmp(text, "ON")) return AC_ON;
  if (!strcmp(text, "OFF")) return AC_OFF;
  if (!strcmp(text, "UP")) return AC_UP;
  if (!strcmp(text, "DOWN")) return AC_DOWN;
  if (!strcmp(text, "STATUS")) return AC_STATUS;
  if (strlen(text) == 6 && !strncmp(text, "SET ", 4) &&
      text[4] >= '1' && text[4] <= '3' && text[5] >= '0' && text[5] <= '9') {
    const int t = 10 * (text[4] - '0') + text[5] - '0';
    if (t >= 17 && t <= 30) return t;
  }
  return -1;
}
}

AcControl* AcControl::active_ = nullptr;

void AcControl::begin() {
  active_ = this;
  radio_.begin();
#ifdef POLYGLOT_IR_BRIDGE
  ir_bridge::begin();
#endif
#ifdef POLYGLOT_BLE_NOTIFY
  ble_notify::begin();  // after the radio, as AcRadio::begin() requires
#endif
#ifdef POLYGLOT_AC_WIRED
  xTaskCreate(worker, "ac-ir", 6144, this, 1, &worker_);
  if (role_ == REPEAT_SENDER) {
    const uint16_t saved = polyglot::ac_sender::loadAuto();
    const auto side = [](uint8_t v) { return v == 0 || (v >= 17 && v <= 30) ? int{v} : -1; };
    applyAuto(side(saved >> 8), side(saved & 0xFF));
  }
  armed_ = true;  // the receiver emits only while the sender asks
#else
  if (role_ == 'B') {
    setpoint_ = polyglot::ac_sender::lastSetpoint();
    xTaskCreate(worker, "ac-ir", 6144, this, 1, &worker_);
  }
#ifdef POLYGLOT_A_IR_PIN
  if (role_ == 'A') {
    armed_ = polyglot::ac_sender::repeatArmed();
    xTaskCreate(worker, "ac-ir-repeat", 6144, this, 1, &worker_);
  }
#endif
#endif
#ifndef POLYGLOT_AC_WIRED
  bleReady_ = beginAcBle(role_);
#endif
}

const char* AcControl::readiness() const {
#ifdef POLYGLOT_AC_WIRED
  if (!radio_.ready()) return "LoRa unavailable";
  return role_ == REPEAT_SENDER ? "USB + LoRa ready" : "LoRa ready";
#else
  if (!bleReady_) return "Bluetooth unavailable";
  return radio_.ready() ? "Bluetooth + LoRa ready" : "LoRa unavailable";
#endif
}

void AcControl::worker(void* arg) {
  auto& self = *static_cast<AcControl*>(arg);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (self.job_.load() != Job::Running) continue;
#ifdef POLYGLOT_AC_WIRED
    self.result_ = polyglot::ac_sender::sendRepeat(self.requested_);  // no per-send flash writes
    self.job_.store(Job::Done);
    continue;
#else
#ifdef POLYGLOT_A_IR_PIN
    if (self.role_ == 'A') {
      self.result_ = polyglot::ac_sender::sendRepeat(self.requested_);
      self.job_.store(Job::Done);
      continue;
    }
#endif
    const int cmd = self.requested_;
    using polyglot::ac_sender::send;
    if (cmd == AC_ON) self.result_ = send(Command::On);
    else if (cmd == AC_OFF) self.result_ = send(Command::Off);
    else if (cmd == AC_UP) self.result_ = send(Command::Increase);
    else if (cmd == AC_DOWN) self.result_ = send(Command::Decrease);
    else self.result_ = send(Command::Set, cmd);
    self.job_.store(Job::Done);
#endif
  }
}

bool AcControl::startIr(int cmd) {
  if (!worker_ || irBusy() ||
      (!(cmd >= 17 && cmd <= 30) && cmd != AC_UP && cmd != AC_DOWN && cmd != AC_ON && cmd != AC_OFF))
    return false;
  requested_ = cmd;
  job_.store(Job::Running);
  xTaskNotifyGive(worker_);
  return true;
}

int AcControl::pollIr(int& point) {
  if (job_.load() != Job::Done) return 0;
  point = setpoint_ = polyglot::ac_sender::lastSetpoint();
  job_.store(Job::Idle);
  switch (result_) {
    case Result::Emitted: return 1;
    case Result::NeedSetpoint: return -2;
    case Result::OutOfRange: return -3;
    default: return -1;
  }
}

#ifdef POLYGLOT_AC_WIRED
namespace {
// The sender has a 2% hourly airtime limit, shared with link pings. The receiver
// repeats infrared locally between messages.
constexpr size_t MAX_REPLY = 64;
constexpr uint32_t AUTO_IR_MS = 1000, AUTO_RADIO_MS = 30000, STOP_HOLD_MS = 2000;

// "-" = silent, "0" = off, or 17..30. Advances past the value.
bool parseSide(const char*& p, int& out) {
  if (*p == '-') { out = -1; ++p; return true; }
  if (*p == '0') { out = 0; ++p; return true; }
  if (p[0] < '1' || p[0] > '3' || p[1] < '0' || p[1] > '9') return false;
  out = 10 * (p[0] - '0') + p[1] - '0';
  p += 2;
  return out >= 17 && out <= 30;
}
}

void AcControl::applyAuto(int nodeA, int nodeB) {
  autoA_ = nodeA;
  autoB_ = nodeB;
  autoSent_ = 0;
  lastAutoMs_ = millis() - AUTO_IR_MS;
  if (nodeB >= 0) radio_.textRepeat().start(millis(), {nodeB, AUTO_IR_MS, AUTO_RADIO_MS});
  else radio_.textRepeat().stop();
}

bool AcControl::setAuto(int nodeA, int nodeB) {
  const auto byte = [](int v) { return static_cast<uint8_t>(v < 0 ? 0xFF : v); };
  const bool saved = polyglot::ac_sender::saveAuto(static_cast<uint16_t>(byte(nodeA) << 8 | byte(nodeB)));
  // Stop even if flash fails. Start only a command that was saved.
  if (saved || (nodeA < 0 && nodeB < 0)) applyAuto(nodeA, nodeB);
  return saved;
}

void AcControl::pollAuto() {
  if (autoJob_ && job_.load() == Job::Done) {
    if (result_ == Result::Emitted) {
      ++autoSent_;
#ifdef POLYGLOT_A_IR_PIN
      ++emissions_;  // shown on A's screen
#endif
    }
    autoJob_ = false;
    job_.store(Job::Idle);
  }
  if (autoA_ < 0 || !worker_ || irBusy() || millis() - lastAutoMs_ < AUTO_IR_MS) return;
  lastAutoMs_ = millis();
  requested_ = autoA_;
  autoJob_ = true;
  job_.store(Job::Running);
  xTaskNotifyGive(worker_);
}

// Holding PRG for 2 s stops and clears the saved command. The button must first be
// seen released, because it shares GPIO0 with the USB bridge's boot control.
void AcControl::pollStopButton() {
  if (digitalRead(board::PRG_BUTTON) != LOW) {
    buttonReleased_ = true;
    buttonDown_ = false;
    return;
  }
  if (!buttonReleased_) return;
  if (!buttonDown_) { buttonDown_ = true; buttonSince_ = millis(); }
  else if (autoActive() && millis() - buttonSince_ >= STOP_HOLD_MS) setAuto(-1, -1);
}

void AcControl::publish(const char* text) {
  Serial.println(text);
}

// USB console: one command per line, one reply line each. Both boards can be read.
// Only the LoRa sender takes commands, so the receiver can only be controlled by radio.
#ifdef POLYGLOT_IR_BRIDGE
// Wormhole IR bridge commands on A's console. True if `line` was one of them.
bool AcControl::bridgeCommand(const char* line) {
  const char* spec = nullptr;
  bool remote = false;
  if (!strncmp(line, "IR SEND ", 8)) spec = line + 8;
  else if (!strncmp(line, "@ir send ", 9)) spec = line + 9;
  else if (!strncmp(line, "IR REMOTE ", 10)) spec = line + 10, remote = true;
  else if (!strncmp(line, "@ir remote ", 11)) spec = line + 11, remote = true;
  char reply[ir_bridge::SPEC_MAX + 32];
  if (!strcmp(line, "IRRX?")) {
    ir_bridge::formatLast(reply, sizeof(reply));
  } else if (!strncmp(line, "IRRAW? ", 7)) {
    ir_bridge::formatRaw(strtoul(line + 7, nullptr, 10), reply, sizeof(reply));
  } else if (!strncmp(line, "IRBUF ", 6) && role_ == REPEAT_SENDER) {
    if (const char* error = ir_bridge::fillRaw(line + 6, reply, sizeof(reply))) snprintf(reply, sizeof(reply), "%s", error);
  } else if (!strncmp(line, "IR SENDRAW ", 11) && role_ == REPEAT_SENDER) {
    if (irBusy()) snprintf(reply, sizeof(reply), "IRTX BUSY RAW");
    else ir_bridge::transmitRaw(line + 11, POLYGLOT_A_IR_PIN, reply, sizeof(reply));
  } else if (!spec) {
    return false;
  } else if (role_ != REPEAT_SENDER) {
    snprintf(reply, sizeof(reply), "LORA ONLY");
  } else if (!remote) {
    if (irBusy()) snprintf(reply, sizeof(reply), "IRTX BUSY %s", spec);
    else ir_bridge::transmit(spec, POLYGLOT_A_IR_PIN, reply, sizeof(reply));
  } else if (const char* error = ir_bridge::check(spec)) {
    snprintf(reply, sizeof(reply), "IRTX ERROR %s", error);
  } else {
    char text[drivelink::protocol::MAX_PAYLOAD + 1];
    if (snprintf(text, sizeof(text), "IR %s", spec) >= static_cast<int>(sizeof(text)))
      snprintf(reply, sizeof(reply), "IRTX ERROR too long for LoRa (max %u chars)",
               (unsigned)drivelink::protocol::MAX_PAYLOAD);
    else if (!radio_.sendBridgeText(text)) snprintf(reply, sizeof(reply), "IRTX ERROR LoRa busy");
    else snprintf(reply, sizeof(reply), "IRTX QUEUED LORA %s", spec);
  }
  Serial.println(reply);
  return true;
}
#endif

void AcControl::pollUsb() {
#ifdef POLYGLOT_IR_BRIDGE
  static char line[ir_bridge::SPEC_MAX + 16];
#else
  static char line[40];
#endif
  static size_t used = 0;
  static bool overflow = false;
  if (Serial.availableForWrite() < static_cast<int>(2 * MAX_REPLY)) return;
  for (unsigned i = 0; i < 64 && Serial.available(); ++i) {
    const int ch = Serial.read();
    if (ch < 0) return;
    if (ch == '\r') continue;
    if (ch != '\n') {
      if (used < sizeof(line) - 1) line[used++] = static_cast<char>(ch);
      else overflow = true;
      continue;
    }
    line[used] = 0;
    const bool tooLong = overflow;
    const bool empty = !used;
    used = 0;
    overflow = false;
    if (tooLong) { Serial.println("ERR too long"); return; }
    if (empty) continue;
#ifdef POLYGLOT_IR_BRIDGE
    if (bridgeCommand(line)) return;
#endif
#ifdef POLYGLOT_BLE_NOTIFY
    if (!strncmp(line, "SAY ", 4) && role_ == REPEAT_SENDER) {
      Serial.println(strlen(line + 4) > drivelink::protocol::MAX_PAYLOAD ? "SAY TOO LONG"
                     : radio_.sendBridgeText(line + 4) ? "SAY QUEUED" : "SAY LORA BUSY");
      return;
    }
#endif
    char reply[MAX_REPLY];
    const bool sender = role_ == REPEAT_SENDER;
    const int pin = role_ == 'A' ? POLYGLOT_A_IR_PIN : POLYGLOT_B_IR_PIN;
    if (!strcmp(line, "INFO")) {
      snprintf(reply, sizeof(reply), "%c IR GPIO%d %s | %s", role_, pin,
               polyglot::ir_probe::isReady() ? "READY" : "FAULT", readiness());
    } else if (!strcmp(line, "PIN?")) {
      uint32_t high = 0, samples = 0;
      polyglot::ac_sender::padCheck(high, samples);
      snprintf(reply, sizeof(reply), "PIN GPIO%d HIGH %lu OF %lu", pin, (unsigned long)high, (unsigned long)samples);
    } else if (!strcmp(line, "DUTY?")) {
      snprintf(reply, sizeof(reply), "DUTY %lu OF %lu PPM", (unsigned long)radio_.dutyPpm(),
               (unsigned long)AcRadio::dutyLimitPpm());
    } else if (!strcmp(line, "HEAR?") && role_ == 'A' && monitor_) {
      snprintf(reply, sizeof(reply), "HEAR %lu LEN %u CODE %06lX", (unsigned long)monitor_->captures,
               (unsigned)monitor_->lastCount, (unsigned long)(monitor_->seen ? monitor_->seenState : 0));
    } else if (!strcmp(line, "RX?") && !sender) {
      snprintf(reply, sizeof(reply), "RX %lu SET %d SENT %lu", (unsigned long)radio_.textRepeat().received(),
               radio_.textRepeat().received() ? repeatTemperature() : -1, (unsigned long)emissions_);
    } else if (!sender) {
      snprintf(reply, sizeof(reply), "LORA ONLY");
    } else if (!strcmp(line, "AUTO?")) {
      snprintf(reply, sizeof(reply), "AUTO A%d B%d SENT %lu ACK %lu", autoA_, autoB_,
               (unsigned long)autoSent_, (unsigned long)radio_.textRepeat().acknowledged());
    } else if (!strcmp(line, "AUTO STOP")) {
      snprintf(reply, sizeof(reply), setAuto(-1, -1) ? "AUTO STOPPED" : "AUTO STOPPED, NOT SAVED");
    } else if (!strncmp(line, "AUTO ", 5)) {
      const char* p = line + 5;
      int nodeA = -1, nodeB = -1;
      const bool ok = parseSide(p, nodeA) && *p++ == ' ' && parseSide(p, nodeB) && !*p &&
                      (nodeA >= 0 || nodeB >= 0);
      if (!ok) snprintf(reply, sizeof(reply), "INVALID COMMAND");
      else if (!radio_.ready()) snprintf(reply, sizeof(reply), "NOT READY");
      else if (!setAuto(nodeA, nodeB)) snprintf(reply, sizeof(reply), "AUTO ERROR");
      else snprintf(reply, sizeof(reply), "AUTO SAVED A%d B%d", nodeA, nodeB);
    } else {
      snprintf(reply, sizeof(reply), "INVALID COMMAND");
    }
    Serial.println(reply);
    return;
  }
}
#else
void AcControl::publish(const char* text) { publishAcBle(text); }

void AcControl::handleBle(const char* text, char* reply, size_t capacity) {
  active_->handle(text, reply, capacity);
}
#endif

void AcControl::handle(const char* text, char* reply, size_t size) {
#ifdef POLYGLOT_A_IR_PIN
  if (role_ == 'A' && (!strcmp(text, "IR24 ON") || !strcmp(text, "IR24 OFF") || !strcmp(text, "IR24?"))) {
    if (strcmp(text, "IR24?")) {
      const bool enable = !strcmp(text, "IR24 ON");
      if (!worker_ || !polyglot::ac_sender::setRepeatArmed(enable)) {
        snprintf(reply, size, "IR ARM ERROR");
        return;
      }
      if (armed_ != enable) radio_.textRepeat().cancelIr();
      armed_ = enable;
    }
    snprintf(reply, size, "IR %s %lu", armed_ ? "ON" : "OFF", (unsigned long)emissions_);
    return;
  }
#endif
  auto& repeat = radio_.textRepeat();
  if (!strcmp(text, "REPEAT?")) {
    if (role_ == 'A') snprintf(reply, size, "B RX %lu", (unsigned long)repeat.received());
    else snprintf(reply, size, "%s ACK %lu", repeat.active() ? "ON" : "OFF", (unsigned long)repeat.acknowledged());
    return;
  }
  if (role_ == 'B' && (!strcmp(text, "REPEAT 24") || !strcmp(text, "REPEAT AC OFF") ||
                       !strncmp(text, "COOL ", 5))) {
    AcRepeatSettings settings;
    const char* wire = !strcmp(text, "REPEAT 24") ? "COOL 24" :
                       !strcmp(text, "REPEAT AC OFF") ? "COOL 0 1000 1000" : text;
    if (AcRepeatSettings::parse(wire, settings) && radio_.ready() && repeat.start(millis(), settings)) {
      if (settings.temperature == AcRepeatSettings::off) snprintf(reply, size, "REPEATING OFF");
      else snprintf(reply, size, "REPEATING %dC", settings.temperature);
    } else snprintf(reply, size, "NOT READY");
    return;
  }
  if (role_ == 'B' && !strcmp(text, "REPEAT OFF")) {
    repeat.stop();
    snprintf(reply, size, "REPEAT STOPPED");
    return;
  }
  const int cmd = parseCommand(text);
  const char* result = "WAITING";
  if (cmd < 0) result = "INVALID COMMAND";
  else if (waitingLocal_ || waitingRelay_) result = "BUSY";
  else if (role_ == 'A') {
    if (!radio_.ready()) result = "NOT READY";
    else if (!radio_.submit(cmd)) result = "BUSY";
    else waitingRelay_ = true;
  } else if (cmd == AC_STATUS) result = irBusy() ? "BUSY" : "STATUS";
  else if (!worker_) result = "NOT READY";
  else if (!startIr(cmd)) result = "BUSY";
  else waitingLocal_ = true;
  formatReply(reply, size, result, setpoint_);
}

#ifdef POLYGLOT_A_IR_PIN
void AcControl::pollRepeatIr() {
  if (job_.load() == Job::Done) {
    if (result_ == Result::Emitted) ++emissions_;
    job_.store(Job::Idle);
  }
  if (armed_ && !irBusy() && radio_.textRepeat().takeIrSlot(millis())) startIr(repeatTemperature());
}
#endif

void AcControl::tick() {
  radio_.tick();
#ifdef POLYGLOT_A_IR_PIN
  if (role_ == REPEAT_RECEIVER) pollRepeatIr();
#endif
  char reply[21];
  if (waitingRelay_ && !radio_.busy()) {
    waitingRelay_ = false;
    formatReply(reply, sizeof(reply), radio_.status(), radio_.setpoint());
    publish(reply);
  }
  if (waitingLocal_ && job_.load() == Job::Done) {
    int point = 0;
    const int code = pollIr(point);
    waitingLocal_ = false;
    const char* state = code == 1 ? "IR SENT" : code == -2 ? "NEED SET" :
                        code == -3 ? "LIMIT" : result_ == Result::Busy ? "BUSY" : "IR ERROR";
    formatReply(reply, sizeof(reply), state, point);
    publish(reply);
  }
#ifdef POLYGLOT_IR_BRIDGE
  if (role_ == REPEAT_RECEIVER && !irBusy()) ir_bridge::poll(POLYGLOT_B_IR_PIN);
#endif
#ifdef POLYGLOT_BLE_NOTIFY
  static uint32_t lastLink = 0;
  if (millis() - lastLink >= 1000) {
    lastLink = millis();
    int rssi = 0, snr = 0;
    bool up = false;
    char status[32];
    if (radio_.linkStatus(rssi, snr, up)) snprintf(status, sizeof(status), "LINK %d %d %d", rssi, snr, up ? 1 : 0);
    else snprintf(status, sizeof(status), "LINK none");
    ble_notify::sendStatus(status);
  }
#endif
#ifdef POLYGLOT_AC_WIRED
  pollUsb();
  if (role_ == REPEAT_SENDER) {
    pollStopButton();
    pollAuto();
  }
#else
  if (bleReady_) pollAcBle(handleBle);
#endif
}
}
#endif
