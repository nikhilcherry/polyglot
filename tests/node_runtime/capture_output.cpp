// Exercise the actual receiver-to-USB bridge without opening a serial port.
#include "app/finale_usb.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {
class EdgeInput : public polyglot::EdgeSource {
 public:
  bool pop(polyglot::Edge& out) override { return ring.pop(out); }

  polyglot::EdgeStatus status() override {
    polyglot::EdgeStatus state;
    state.stable = ring.empty();
    state.lineHigh = high;
    state.hardwareValid = true;
    state.seen = state.hardware = state.secondHardware = count;
    return state;
  }
  void edge(uint64_t time, bool level) {
    high = level;
    ++count;
    ring.push(time, level);
  }

 private:
  polyglot::EdgeRing<32> ring;
  bool high = true;
  uint32_t count = 0;
};

struct Observer : polyglot::CaptureObserver {
  explicit Observer(finale::CaptureOutput& output) : output(output) {}
  void observeCapture(const polyglot::Capture& c) override { output.observe(c, triggers); }
  finale::CaptureOutput& output;
  polyglot::TriggerTable triggers;
};

class ShortWrites : public finale::UsbOutput {
 public:
  size_t credit = 11;
  size_t available() const override { return credit; }
  size_t writeSome(const char* data, size_t size) override {
    if (++calls % 4 == 0) return 0;
    const auto accepted = std::min(size, size_t{3});
    bytes.append(data, accepted);
    return accepted;
  }
  std::string bytes;
  unsigned calls = 0;
};

class FenceReply {
 public:
  const char* reply() const { return pending ? "{\"ev\":\"reply\",\"seq\":1}\n" : nullptr; }
  size_t replySize() const { return std::char_traits<char>::length(reply()); }
  uint32_t throughSeq() const { return 1; }
  void consumeReply() { pending = false; }
  void refreshReplyHealth() { ++refreshes; }
  bool pending = true;
  unsigned refreshes = 0;
};
class StopReply {
 public:
  const char* reply() const { return bytes.empty() ? nullptr : bytes.c_str(); }
  size_t replySize() const { return bytes.size(); }
  uint32_t throughSeq() const { return fence.seq; }
  void consumeReply() { bytes.clear(); }
  void refreshReplyHealth() {}
  polyglot::Fence fence;
  std::string bytes;
};

// Four queued raw records own the entire FIFO when Stop takes its fence.
// Match a new press while the first raw line is stalled, then another while
// the Stop reply is stalled. Also exercise the sticky-loss version of this trace.
void stopUnderBackpressure(bool drop) {
  constexpr const char* boot = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  constexpr const char* experiment = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  EdgeInput source;
  polyglot::CaptureEngine receiver(source);
  polyglot::PressGate presses;
  finale::CaptureOutput output(receiver, presses);
  Observer observer(output);
  const polyglot::DecodedCode button{"NEC", 32, 0x20DF10EF};
  observer.triggers.codes[0] = &button;
  polyglot::RuleRef rule{1, 1, true};
  ShortWrites port;
  finale::UsbLines mux;
  StopReply api;

  uint64_t us = 1000000;
  receiver.begin(us, true, &observer);
  presses.begin(us / 1000);
  auto capture = [&](const std::vector<uint32_t>& durations) {
    bool high = false;
    source.edge(++us, high);
    for (auto duration : durations) {
      high = !high;
      source.edge(us += duration, high);
      receiver.poll(us);
    }
    assert(high);
    receiver.poll(us += 55000);
  };
  auto pump = [&] { mux.pump(api, output, boot, port, us / 1000); };

  polyglot::Fence start;
  assert(receiver.startExperiment(experiment, us, start) == polyglot::ExperimentResult::Ok);
  for (unsigned i = 0; i < polyglot::CAPTURE_QUEUE; ++i) capture({500, 600, 700});
  pump();
  assert(!port.bytes.empty() && port.bytes.find('\n') == std::string::npos);
  port.credit = 0;
  if (drop) capture({500, 600, 700});
  assert(receiver.stopExperiment(experiment, us, api.fence) == polyglot::ExperimentResult::Ok);
  presses.block(us / 1000);
  assert(api.fence.seq == polyglot::CAPTURE_QUEUE + drop && api.fence.captureLoss == drop);
  api.bytes = "{\"ev\":\"reply\",\"seq\":" + std::to_string(api.fence.seq) +
              ",\"capture_loss\":" + (drop ? "true" : "false") + "}\n";

  std::vector<uint32_t> nec{9000, 4500};
  for (int bit = 31; bit >= 0; --bit) {
    nec.push_back(560);
    nec.push_back((button.value >> bit) & 1 ? 1690 : 560);
  }
  nec.push_back(560);
  auto press = [&] {
    receiver.poll(us += 1000000);
    capture(nec);
    receiver.poll(us += 750000);
    pump();
    assert(presses.poll(us / 1000, receiver.receiverIdle(), 0, &rule, 1) == 1);
    assert(presses.poll(us / 1000, receiver.receiverIdle(), 0, &rule, 1) == 0);
  };
  press();
  assert(receiver.queued() == polyglot::CAPTURE_QUEUE);
  port.credit = 11;
  for (unsigned i = 0; i < 2000 && receiver.queued(); ++i) pump();
  assert(!receiver.queued() && api.reply());
  while (port.bytes.back() == '\n') pump();  // first bytes of the pending stop reply
  port.credit = 0;
  press();
  port.credit = 11;
  for (unsigned i = 0; i < 500; ++i) pump();
  assert(!api.reply() && receiver.captureLoss() == drop);
  std::fputs(port.bytes.c_str(), stdout);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2) {
    stopUnderBackpressure(std::string(argv[1]) == "loss");
    return 0;
  }
  constexpr const char* boot = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  constexpr const char* experiment = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  EdgeInput source;
  polyglot::CaptureEngine receiver(source);
  polyglot::PressGate presses;
  finale::CaptureOutput output(receiver, presses);
  Observer observer(output);
  ShortWrites port;
  uint64_t now = 1000000;
  receiver.begin(now, true, &observer);
  receiver.poll(now);
  presses.begin(now / 1000);
  polyglot::Fence begin;
  assert(receiver.startExperiment(experiment, now, begin) == polyglot::ExperimentResult::Ok);
  auto capture = [&]() {
    source.edge(++now, false);
    source.edge(now += 500, true);
    source.edge(now += 600, false);
    source.edge(now += 700, true);
    now += 55000;
    receiver.poll(now);
  };
  capture();
  const auto first = receiver.fence(now);
  assert(first.seq == 1);
  capture();
  assert(receiver.queued() == 2);
  finale::UsbLines mux;
  FenceReply api;
  polyglot::LightProgress event;
  event.stage = polyglot::LightStage::Heard;
  event.message.id = 0x123400000001ULL;
  event.message.action = 240;
  mux.progress(event);
  for (int i = 0; i < 500 && api.pending; ++i)
    mux.pump(api, output, boot, port, now / 1000);
  assert(!api.pending && api.refreshes >= 1);
  assert(!output.busy() && !output.pendingThrough(first.seq) && receiver.queued() == 1);
  mux.captureLoss();
  for (int i = 0; i < 500 && receiver.queued(); ++i)
    mux.pump(api, output, boot, port, now / 1000);
  assert(receiver.queued() == 0);
  std::fputs(port.bytes.c_str(), stdout);
  capture();
  // Once disconnected the independent node cannot block on a laptop's receive queue.
  output.pump(boot, nullptr, now / 1000);
  assert(receiver.queued() == 0 && receiver.captureLoss());
}
