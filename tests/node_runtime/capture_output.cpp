// Exercise the actual receiver-to-USB bridge without opening a serial port.
#include "app/finale_usb.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>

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

class ShortWrites : public finale::UsbOutput {
 public:
  size_t available() const override { return 11; }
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
}  // namespace

int main() {
  constexpr const char* boot = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  constexpr const char* experiment = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  EdgeInput source;
  polyglot::CaptureEngine receiver(source);
  polyglot::PressGate presses;
  polyglot::TriggerTable triggers;
  finale::CaptureOutput output(receiver, presses);
  ShortWrites port;
  uint64_t now = 1000000;
  receiver.begin(now, true);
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
    mux.pump(api, output, triggers, boot, port, now / 1000);
  assert(!api.pending && api.refreshes >= 1);
  assert(!output.busy() && !output.pendingThrough(first.seq) && receiver.queued() == 1);
  mux.captureLoss();
  for (int i = 0; i < 500 && receiver.queued(); ++i)
    mux.pump(api, output, triggers, boot, port, now / 1000);
  assert(receiver.queued() == 0);
  std::fputs(port.bytes.c_str(), stdout);
  capture();
  // Once disconnected the independent node cannot block on a laptop's receive queue.
  output.pump(triggers, boot, nullptr, now / 1000);
  assert(receiver.queued() == 0 && receiver.captureLoss());
}
