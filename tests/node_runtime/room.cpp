// Linux software-in-the-loop fixture. U carries unmodified USB bytes and P carries
// a human's simulated GPIO waveform. Each input advances the virtual board clocks.
// Only this test executable understands the envelope. Its IP is fixed to loopback.
#include "app/finale_radio.h"
#include "app/finale_usb.h"
#include "common/sim_medium.h"
#include "link/receive_pipeline.h"
#include "polyglot/serial_api.h"
#include "polyglot/wiz.h"
#include "../storage_native/file_flash.h"

#include <array>
#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace drivelink;
using namespace polyglot;

namespace {
constexpr uint32_t LOCAL = 0x7f000001;
constexpr uint32_t EPOCH = 0x53494d31;
uint32_t sampleRandom() { return 0; }

class Edges final : public EdgeSource {
 public:
  bool pop(Edge& edge) override { return pending.pop(edge); }
  EdgeStatus status() override {
    EdgeStatus s;
    s.stable = pending.empty();
    s.lineHigh = high;
    s.hardwareValid = true;
    s.seen = seen;
    s.hardware = seen % HARDWARE_COUNT_MODULUS;
    s.secondHardware = seen % SECOND_COUNT_MODULUS;
    return s;
  }
  void change(uint64_t us) {
    high = !high;
    pending.push(us, high);
    ++seen;
  }
 private:
  EdgeRing<2048> pending;
  bool high = true;
  uint32_t seen = 0;
};

class Pipe final : public finale::UsbOutput {
 public:
  void setCredit(int amount) { credit = amount; }
  size_t available() const override { return credit < 0 ? 31 : std::min(31, credit); }
  size_t writeSome(const char* data, size_t n) override {
    if (credit >= 0) credit -= static_cast<int>(n);
    std::cout.write(data, n);
    std::cout.flush();
    return n;
  }
 private:
  int credit = -1;
};

class Board final : public LightServices {
 public:
  Board(sim::Medium& air, char role, const char* path, bool initialize, const std::array<WizPeer, 3>& peers)
      : flash(path), store(flash, 2), radio(air), receiver(protocol::lights::enrolled(role)),
        link({protocol::lights::enrolled(role), 1000000, 0, 2000, 20, 200, 10},
             link::defaultMacConfig(protocol::lights::enrolled(role)), radio, duty, power, peersOnAir, sampleRandom),
        app(link, *this), peers_(peers) {
    assert(flash.ready);
    if (initialize) assert(store.provision(EPOCH));
    assert(store.boot() && store.epoch() == EPOCH);
    if (role == 'A') assert(store.reserveIds());
    link.begin(0);
    app.begin(0, store.epoch(), store.highWater());
  }
  bool nextId(uint64_t& id) override { return store.nextId(id); }
  bool storageHealthy() const override { return store.healthy(); }
  bool bulbsReady() const override { return true; }
  bool startSave(uint64_t id) override {
    saved_ = store.saveHighWater(id) ? id : 0;
    return saved_ != 0;
  }
  SavePoll pollSave(uint64_t id) override { return id == saved_ ? SavePoll::Verified : SavePoll::Error; }
  bool startBulbs(uint64_t id, bool on, uint32_t now) override {
    return wiz.start(id, on, now, LOCAL, peers_.data(), peers_.size());
  }
  BulbPoll pollBulbs(uint64_t id, uint32_t now) override { return wiz.poll(id, now); }
  void stopBulbs(uint64_t id) override { wiz.stop(id); }
  void progress(const LightProgress& e) override { if (lines) lines->progress(e); }

  void tick(uint32_t ms) {
    finale::pumpRadio(radio, receiver, link, app, [ms]() { return ms; });
  }

  FileFlash flash;
  Store store;
  sim::Radio radio;
  link::DutyCycleLimiter duty{3600000, 20};
  link::PowerControl power{{-9, 0, 0, 10, 3, 3, -7.5, -121, 1}};
  link::PeerTable peersOnAir{30000, 300000};
  link::ReceivePipeline receiver;
  link::LinkManager link;
  Automation app;
  WizTransaction wiz;
  finale::UsbLines* lines = nullptr;
 private:
  std::array<WizPeer, 3> peers_;
  uint64_t saved_ = 0;
};

class Room final : public SerialServices, public StoreExecutor, public CaptureObserver {
 public:
  Room(char** args, bool fresh, const std::array<WizPeer, 3>& peers)
      : a(air, 'A', args[1], fresh, peers), b(air, 'B', args[2], fresh, peers),
        api(a.store, capture, *this, boot, true, this) {
    nonce(boot);
    a.lines = &lines;
    capture.begin(0, true, this);
    gate.begin(0);
    advance(8000);
  }
  void observeCapture(const Capture& frame) override {
    monitor.observe(frame);
    output.observe(frame, saving ? TriggerTable{} : a.store.triggers());
  }
  const AcMonitor* acMonitor() const override { return &monitor; }
  bool actionBusy() const override { return a.app.busy(); }
  const char* submit(uint8_t action, uint64_t& id) override { return a.app.submit(action, 0, ms, id); }
  void nonce(char out[33]) override {
    std::random_device rng;
    for (unsigned i = 0; i < 32; ++i) out[i] = "0123456789abcdef"[rng() & 15];
    out[32] = 0;
  }
  const char* start(const StoreMutation& change) override {
    if (saving) return "busy";
    writing = change;
    saving = true;
    due = ms + 90;
    return nullptr;
  }
  bool finished(const char*& error) override {
    if (!saving || ms < due) return false;
    error = writing.perform(a.store);
    saving = false;
    return true;
  }
  void advance(unsigned delay) {
    while (delay--) {
      ++ms;
      air.step(ms);
      a.tick(ms);
      b.tick(ms);
      const auto us = uint64_t(ms) * 1000;
      capture.poll(us);
      api.tick(us);
      lines.pump(api, output, boot, port, ms);
      RuleRef refs[32];
      auto count = saving ? 0 : a.store.ruleRefs(refs);
      const auto rule = gate.poll(ms, capture.receiverIdle(), saving ? 0 : a.store.generation(), refs, count);
      if (rule && !capture.experimentActive()) {
        uint64_t id;
        a.app.submit(a.store.ruleAction(rule), rule, ms, id);
      }
      // Give the independent UDP peer processes time to respond in wall time.
      if (b.wiz.active()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  void usb(const std::string& bytes) {
    const auto before = capture.experimentActive();
    for (char c : bytes + "\n") {
      assert(api.accepting());
      api.feed(c, uint64_t(ms) * 1000);
    }
    if (before != capture.experimentActive()) gate.block(ms);
    advance(650); // even a maximum list reply drains through the short-write sink
  }
  void credit(int amount) { port.setCredit(amount); }
  void press(std::istringstream& input, bool separate) {
    if (separate) advance(1000);
    uint64_t us = uint64_t(ms) * 1000;
    edges.change(us);
    uint32_t duration;
    size_t count = 0;
    while (input >> duration) {
      assert(duration && duration < CAPTURE_IDLE_US && ++count <= MAX_TIMINGS);
      us += duration;
      edges.change(us);
      capture.poll(us);
    }
    assert(input.eof() && count % 2);
    ms = uint32_t((us + 999) / 1000);
    advance(separate ? 1300 : 60);
  }

 private:
  StoreMutation writing{StoreMutation::Clear};
  bool saving = false;
  uint32_t ms = 0, due = 0;
  sim::Medium air;
  Board a, b;
  Edges edges;
  CaptureEngine capture{edges};
  AcMonitor monitor;
  PressGate gate;
  finale::CaptureOutput output{capture, gate};
  finale::UsbLines lines;
  Pipe port;
  char boot[33]{};
  SerialApi api;
};
} // namespace

int main(int argc, char** argv) {
  if (argc != 7) return 2;
  std::array<WizPeer, 3> peers;
  for (unsigned i = 0; i < peers.size(); ++i) {
    const int port = std::stoi(argv[4 + i]);
    if (port < 1 || port > 65535) return 2;
    peers[i] = {0x020000000001ULL + i, LOCAL, static_cast<uint16_t>(port)};
  }
  const std::string mode(argv[3]);
  if (mode != "existing" && mode != "fresh") return 2;
  Room room(argv, mode == "fresh", peers);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.rfind("U ", 0) == 0) room.usb(line.substr(2));
    else if (line.rfind("C ", 0) == 0) room.credit(std::stoi(line.substr(2)));
    else if (line == "T") {
      room.advance(1300);
      std::cerr << "settled\n";
    } else if (line.rfind("P ", 0) == 0 || line.rfind("F ", 0) == 0) {
      std::istringstream in(line.substr(2));
      room.press(in, line[0] == 'P');
    } else return 2;
  }
}
