// Exercise the deployed sender and receiver against captured RMT items and an
// NVS value which spans process restarts. No serial, radio or GPIO is used.
#include "app/finale_ac_sender.h"
#include "app/finale_ir_probe.h"
#include "polyglot/ac_ir.h"
#include <nvs.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace ac = polyglot::ac_sender;
namespace ir = polyglot::ir_probe;
namespace {
std::string storePath;
std::vector<rmt_item32_t> waveform;
int staged = 0, sends = 0, failCommitValue = -1, commits = 0;
std::string stagedKey;
bool nodeARepeat = false;
std::string keyPath(const std::string& key) {
  return key == "last" ? storePath : storePath + "." + key;
}
bool held = false, timeout = false, failPending = false;
int durable(const std::string& key = "last") {
  int value = -1;
  std::ifstream(keyPath(key)) >> value;
  return value;
}
}

int nvs_open(const char*, int, nvs_handle_t* handle) { *handle = 1; return ESP_OK; }
int nvs_get_u8(nvs_handle_t, const char* key, uint8_t* value) {
  const int saved = durable(key);
  if (saved == -1) return ESP_ERR_NVS_NOT_FOUND;
  *value = static_cast<uint8_t>(saved);
  return ESP_OK;
}
int nvs_set_u8(nvs_handle_t, const char* key, uint8_t value) { stagedKey = key; staged = value; return ESP_OK; }
int nvs_commit(nvs_handle_t) {
  if (staged == failCommitValue || (failPending && (staged & 0x80))) return -1;
  ++commits;
  std::ofstream(keyPath(stagedKey)) << staged;
  return ESP_OK;
}
void nvs_close(nvs_handle_t) {}
ir::Admission ir::reserveTransmitter() {
  if (held) return Admission::Busy;
  held = true;
  return Admission::Reserved;
}
void ir::releaseTransmitter() { assert(held); held = false; }
int rmt_write_items(int channel, const rmt_item32_t* items, int count, bool wait) {
  assert(held && channel == ir::CHANNEL && !wait);
  if (!nodeARepeat) assert((durable() & 0xE0) == 0x80 && ac::lastSetpoint() == 0);
  ++sends;
  waveform.assign(items, items + count);
  return ESP_OK;
}
int rmt_wait_tx_done(int channel, int ticks) {
  assert(held && channel == ir::CHANNEL && ticks > 288 && ticks <= 400);
  return timeout ? -1 : ESP_OK;
}

static uint32_t receivedState(polyglot::Capture& capture) {
  assert(waveform.size() == 102);
  for (size_t i = 0; i < 50; ++i) {
    const auto& part = waveform[i];
    const auto& repeat = waveform[i+50];
    assert(part.level0 && repeat.level0 && !part.level1 && !repeat.level1);
    assert(part.duration0 == repeat.duration0 && part.duration1 == repeat.duration1);
    capture.timings[capture.count++] = part.duration0;
    if (i != 49) capture.timings[capture.count++] = part.duration1;
  }
  uint32_t decoded = 0;
  assert(polyglot::acDecode(capture, decoded));
  return decoded;
}

static uint32_t receivedState() {
  polyglot::Capture capture;
  return receivedState(capture);
}

int main(int argc, char** argv) {
  assert(argc == 3);
  storePath = argv[1];
  ac::begin();
  assert(sends == 0);
  using ac::Command;
  using ac::Result;
  const std::string mode = argv[2];
  if (mode == "arm-a" || mode == "repeat-a") {
    nodeARepeat = true;
    if (mode == "arm-a") {
      assert(!ac::repeatArmed() && ac::setRepeatArmed(true));
      assert(ac::repeatArmed() && sends == 0);
      return 0;
    }
    assert(ac::repeatArmed() && ac::lastSetpoint() == 0);
    assert(ac::sendRepeat(24) == Result::Emitted && receivedState() == 0xB2BF40);
    assert(ac::sendRepeat(17) == Result::Emitted && receivedState() == 0xB2BF00 && commits == 0);
    assert(ac::sendRepeat(0) == Result::Emitted && receivedState() == 0xB27BE0 && commits == 0);
    assert(ac::sendRepeat(16) == Result::OutOfRange && !held);
    timeout = true;
    assert(ac::sendRepeat(24) == Result::Uncertain && !held);
    assert(ac::setRepeatArmed(false) && !ac::repeatArmed());
    return 0;
  }
  if (mode == "power-first" || mode == "off-first") {
    assert(ac::lastSetpoint() == 0);
    if (mode == "off-first") {
      assert(ac::send(Command::Off) == Result::Emitted && receivedState() == 0xB27BE0);
      assert(ac::lastSetpoint() == -1);
    }
    assert(ac::send(Command::On) == Result::Emitted && receivedState() == 0xB2BF40);
    assert(ac::lastSetpoint() == 24);
    assert(ac::send(Command::Set, 26) == Result::Emitted && receivedState() == 0xB2BFD0);
    assert(ac::send(Command::Off) == Result::Emitted && receivedState() == 0xB27BE0);
    assert(ac::lastSetpoint() == -1);
    return 0;
  }
  if (mode == "power-restore") {
    assert(ac::lastSetpoint() == -1);
    assert(ac::send(Command::Increase) == Result::NeedSetpoint && sends == 0);
    assert(ac::send(Command::Decrease) == Result::NeedSetpoint && sends == 0);
    assert(ac::send(Command::On) == Result::Emitted && sends == 1 && receivedState() == 0xB2BFD0);
    assert(ac::lastSetpoint() == 26);
    timeout = true;
    assert(ac::send(Command::Off) == Result::Uncertain && ac::lastSetpoint() == 0);
    return 0;
  }
  if (mode == "power-interrupted") {
    assert(ac::lastSetpoint() == 0 && ac::send(Command::Increase) == Result::NeedSetpoint);
    assert(ac::send(Command::On) == Result::Emitted && receivedState() == 0xB2BFD0);
    assert(ac::lastSetpoint() == 26);
    return 0;
  }
  if (std::string(argv[2]) == "reboot") {
    assert(ac::lastSetpoint() == 24);
    assert(ac::send(Command::Increase) == Result::Emitted && durable() == 25);
    assert(ac::send(Command::Decrease) == Result::Emitted && durable() == 24);
    timeout = true;
    assert(ac::send(Command::Increase) == Result::Uncertain && durable() == (0x80 | 24));
    assert(ac::lastSetpoint() == 0);
    return 0;
  }
  assert(ac::lastSetpoint() == 0);
  assert(ac::send(Command::Increase) == Result::NeedSetpoint);
  assert(ac::send(Command::Set, 0) == Result::OutOfRange);
  assert(ac::send(Command::Set, 31) == Result::OutOfRange);
  assert(ac::send(static_cast<Command>(99)) == Result::OutOfRange);
  held = true;
  assert(ac::send(Command::Set, 24) == Result::Busy);
  held = false;
  failPending = true;
  assert(ac::send(Command::Set, 24) == Result::StorageError && sends == 0);
  failPending = false;
  for (int target = 17; target <= 30; ++target) {
    assert(ac::send(Command::Set, target) == Result::Emitted);
    assert(ac::lastSetpoint() == target && durable() == target && waveform.size() == 102);
    if (target == 17) assert(ac::send(Command::Decrease) == Result::OutOfRange);
    if (target == 30) assert(ac::send(Command::Increase) == Result::OutOfRange);
    polyglot::Capture capture;
    const uint32_t decoded = receivedState(capture);
    std::printf("%d %06X", target, unsigned(decoded));
    for (unsigned i = 0; i < capture.count; ++i) std::printf(" %u", unsigned(capture.timings[i]));
    assert(waveform[49].duration1 == 5150);
    unsigned tail = waveform[99].duration1;
    for (size_t i = 100; i < waveform.size(); ++i) {
      assert(!waveform[i].level0 && !waveform[i].level1);
      tail += waveform[i].duration0 + waveform[i].duration1;
    }
    std::printf(" %u\n", tail);
  }
  assert(sends == 14);
  failCommitValue = 24;
  assert(ac::send(Command::Set, 24) == Result::Uncertain && durable() == (0x80 | 30));
  assert(ac::send(Command::Increase) == Result::NeedSetpoint);
  failCommitValue = -1;
  assert(ac::send(Command::Set, 24) == Result::Emitted);
}
