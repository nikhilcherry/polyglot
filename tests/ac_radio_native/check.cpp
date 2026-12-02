// Exercise both endpoints of the authenticated command exchange without a radio or emitter.
#include "app/finale_ac_radio.h"
#include "protocol/polyglot_payload.h"
#include "config/radio_config.h"
#include "common/sim_medium.h"
#include <cassert>
#include <cstring>

using namespace finale;
using drivelink::protocol::Packet;
constexpr char TEST_KEY[] = "8b9aacf0343d02df61be3f8658644278e20909db1bdac11efad54c9c36d49429";

struct Endpoint : AcRadioServices, AcPacketSink {
  explicit Endpoint(char role, int boot)
      : radio(drivelink::protocol::lights::enrolled(role), *this, *this) {
    AcExchange::Nonce seed{};
    seed[0] = boot;
    assert(radio.begin(TEST_KEY, seed));
  }
  AcExchange radio;
  Packet sent;
  int packets = 0, calls = 0, point = 0, lastCooling = 24, command = 0;
  bool stall = false;
  void queue(const Packet& p, uint32_t) override { sent = p; ++packets; }
  int currentSetpoint() const override { return point; }
  bool startIr(int c) override { command = c; ++calls; return true; }
  int pollIr(int& result) override {
    if (stall) return 0;
    result = point;
    if (command == AC_OFF) {
      result = point = -1;
      return 1;
    }
    if (point <= 0 && (command == AC_UP || command == AC_DOWN)) return -2;
    const int next = command == AC_ON ? lastCooling :
                     command == AC_UP ? point + 1 : command == AC_DOWN ? point - 1 : command;
    if (next < 17 || next > 30) return -3;
    result = point = lastCooling = next;
    return 1;
  }
};

struct Room {
  Endpoint a{'A', 1}, b{'B', 2};
  uint32_t t = 100;
  Packet commit(int cmd) {
    assert(a.radio.submit(cmd, t));
    assert(!a.radio.submit(24, t));
    b.radio.receive(a.sent, ++t);
    a.radio.receive(b.sent, ++t);
    return a.sent;
  }
  void finish(const Packet& packet) {
    b.radio.receive(packet, ++t);
    b.radio.tick(++t);
    a.radio.receive(b.sent, ++t);
    assert(!a.radio.busy());
  }
};

uint32_t randomWord() {
  static uint32_t s = 123;
  s = s * 1664525u + 1013904223u;
  return s;
}

struct OnAir : Endpoint {
  explicit OnAir(sim::Medium& medium, char role, int boot)
      : Endpoint(role, boot), adapter(medium), receive(drivelink::protocol::lights::enrolled(role)),
        link({drivelink::protocol::lights::enrolled(role), 10000, 1000, 2000, 20, 200, 10},
             drivelink::link::defaultMacConfig(drivelink::protocol::lights::enrolled(role)),
             adapter, duty, power, peers, randomWord),
        repeat(drivelink::protocol::lights::enrolled(role), link) { link.begin(0); }
  sim::Radio adapter;
  drivelink::link::DutyCycleLimiter duty{drivelink::radio_config::DUTY_CYCLE_WINDOW_MS,
                                        drivelink::radio_config::DUTY_CYCLE_ENFORCED_PERMILLE};
  drivelink::link::PowerControl power{{-9, 0, 0, 10, 3, 3, -7.5, -121, 1}};
  drivelink::link::PeerTable peers{30000,300000};
  drivelink::link::ReceivePipeline receive;
  drivelink::link::LinkManager link;
  CoolRepeat repeat;
  void queue(const Packet& packet, uint32_t now) override { link.queueAc(packet, now); }
  void tick(uint32_t now) { pumpAcRadio(adapter, receive, link, radio, [now](){return now;}, &repeat); }
};

void throughMac() {
  sim::Medium medium;
  OnAir a(medium,'A',1), b(medium,'B',2);
  a.adapter.dropNextOutgoing = 1;
  assert(a.radio.submit(25, 0));
  uint32_t now = 0;
  while (a.radio.busy() && now < 8000) {
    medium.step(++now);
    a.tick(now);
    b.tick(now);
  }
  assert(!std::strcmp(a.radio.status(), "IR SENT") && a.radio.setpoint() == 25);
  assert(medium.truth.lostForced == 1 && b.calls == 1);
  for (OnAir* board : {&a, &b}) {
    assert(board->adapter.framesSent && board->adapter.channelChecks >= board->adapter.framesSent);
    assert(board->adapter.maxPowerSeen <= drivelink::radio_config::TX_POWER_MAX_DBM);
    assert(board->link.macStats().airtimeChargedUs && board->duty.usedUs(now) <= board->duty.budgetUs());
  }
}

void reverseText() {
  sim::Medium medium;
  OnAir a(medium,'A',1), b(medium,'B',2);
  assert(!a.repeat.start(0));
  assert(b.repeat.start(0));
  uint32_t now = 0;
  while (now < 25000) {
    medium.step(++now);
    b.tick(now);
    a.tick(now);
    if (now == 12000) assert(b.repeat.start(now)); // reconnect and start again
  }
  assert(a.repeat.received() == 3 && b.repeat.acknowledged() == 3);
  assert(!a.calls && !b.calls);
  b.repeat.stop();
  while (now < 36000) {
    medium.step(++now);
    b.tick(now);
    a.tick(now);
  }
  assert(a.repeat.received() == 3 && !b.repeat.active());
}

void configurableRepeat() {
  sim::Medium medium;
  OnAir a(medium,'A',1), b(medium,'B',2);
  assert(b.repeat.start(0,{17,1000,3500}));
  unsigned emissions = 0;
  uint32_t lastEmission = 0;
  for (uint32_t now = 1; now < 8600; ++now) {
    medium.step(now); b.tick(now); a.tick(now);
    if (a.repeat.takeIrSlot(now)) {
      assert(a.repeat.temperature() == 17);
      if (emissions) assert(now - lastEmission == 1000);
      ++emissions;
      lastEmission = now;
    }
  }
  assert(emissions == 9 && a.repeat.received() == 3);
  assert(b.repeat.start(8600,{30,500,1300}));
  for (uint32_t now = 8600; now < 11200; ++now) {
    medium.step(now); b.tick(now); a.tick(now);
    if (a.repeat.takeIrSlot(now)) assert(a.repeat.temperature() == 30);
  }
  assert(a.repeat.temperature() == 30);
  b.repeat.stop();
  for (uint32_t now = 11200; now < 12500; ++now) {
    medium.step(now); b.tick(now); a.tick(now);
    if (now >= 11500) assert(!a.repeat.takeIrSlot(now));
  }
  Packet packet{};
  packet.header.type = drivelink::protocol::MessageType::Text;
  packet.header.senderId = drivelink::protocol::lights::enrolled('B');
  packet.header.flags = drivelink::protocol::FLAG_ACK_REQUESTED;
  AcRepeatSettings parsed;
  assert(AcRepeatSettings::parse("COOL 0 1000 1000", parsed) && parsed.temperature == AcRepeatSettings::off);
  assert(!AcRepeatSettings::parse("COOL 16 1000 1000", parsed) && !AcRepeatSettings::parse("COOL 31 1000 1000", parsed));
  // OFF reaches A's emitter over the same link and replaces the cooling repeat.
  {
    sim::Medium air;
    OnAir nodeA(air,'A',3), nodeB(air,'B',4);
    assert(nodeB.repeat.start(0,{24,1000,1000}));
    unsigned offs = 0;
    bool off = false;
    for (uint32_t now = 1; now < 9000; ++now) {
      if (now == 3000) assert(nodeB.repeat.start(now,{AcRepeatSettings::off,1000,1000}));
      air.step(now); nodeB.tick(now); nodeA.tick(now);
      if (nodeA.repeat.takeIrSlot(now)) {
        if (nodeA.repeat.temperature() == AcRepeatSettings::off) { off = true; ++offs; }
        else assert(!off);
      }
    }
    assert(offs >= 4);
  }
  const char settings[] = "COOL 28 500 1500";
  std::memcpy(packet.payload, settings, sizeof(settings)-1);
  packet.payloadLength = sizeof(settings)-1;
  uint32_t t = UINT32_MAX - 200;
  a.repeat.observe(packet, t);
  assert(a.repeat.takeIrSlot(t) && !a.repeat.takeIrSlot(t+499));
  assert(a.repeat.takeIrSlot(t+500) && !a.repeat.takeIrSlot(t+3500));
}

#ifdef POLYGLOT_AC_WIRED
// A sends and B emits. The reverse direction is refused.
int main() {
  sim::Medium medium;
  OnAir a(medium,'A',1), b(medium,'B',2);
  assert(!b.repeat.start(0,{17,1000,30000}));
  a.adapter.dropNextOutgoing = 1;  // the first message is lost and must be retried
  assert(a.repeat.start(0,{17,1000,30000}));
  unsigned cold = 0, off = 0;
  for (uint32_t now = 1; now < 12000; ++now) {
    if (now == 6000) assert(a.repeat.start(now,{AcRepeatSettings::off,1000,30000}));
    medium.step(now); a.tick(now); b.tick(now);
    assert(!a.repeat.takeIrSlot(now));
    if (b.repeat.takeIrSlot(now)) {
      if (b.repeat.temperature() == AcRepeatSettings::off) ++off;
      else { assert(b.repeat.temperature() == 17 && !off); ++cold; }
    }
  }
  assert(cold >= 4 && off >= 5 && b.repeat.received() == 2 && a.repeat.acknowledged() >= 1);
  a.repeat.stop();
  for (uint32_t now = 12000; now < 14000; ++now) {
    medium.step(now); a.tick(now); b.tick(now);
    if (now > 13000) assert(!b.repeat.takeIrSlot(now));
  }
}
#else
int main() {
  configurableRepeat();
  reverseText();
  throughMac();
  Room room;
  auto& a = room.a; auto& b = room.b;
  assert(!a.radio.submit(2, 0) && !b.radio.submit(24, 0));
  room.finish(room.commit(AC_STATUS));
  assert(!std::strcmp(a.radio.status(), "STATUS") && a.radio.setpoint() == 0 && b.calls == 0);
  room.finish(room.commit(AC_UP));
  assert(!std::strcmp(a.radio.status(), "NEED SET"));
  room.finish(room.commit(30));
  assert(!std::strcmp(a.radio.status(), "IR SENT") && a.radio.setpoint() == 30);
  room.finish(room.commit(AC_UP));
  assert(!std::strcmp(a.radio.status(), "LIMIT") && a.radio.setpoint() == 30);

  auto commit = room.commit(AC_DOWN);
  auto damaged = commit;
  damaged.payload[4] = 24;
  int calls = b.calls;
  b.radio.receive(damaged, ++room.t);
  assert(b.calls == calls);
  b.stall = true;
  b.radio.receive(commit, ++room.t);
  b.radio.receive(commit, ++room.t);
  b.radio.tick(++room.t);
  assert(b.calls == calls+1 && a.radio.busy());
  b.stall = false;
  b.radio.tick(++room.t);
  // Drop the completion. A's next retry must recover the cached B result.
  room.t += 750;
  a.radio.tick(room.t);
  b.radio.receive(a.sent, ++room.t);
  a.radio.receive(b.sent, ++room.t);
  assert(a.radio.setpoint() == 29 && b.calls == calls+1);

  Room interrupted;
  assert(interrupted.a.radio.submit(22, 0));
  auto request = interrupted.a.sent;
  interrupted.b.radio.receive(request, 1);
  interrupted.a.radio.receive(interrupted.b.sent, 2);
  auto oldCommit = interrupted.a.sent;
  Endpoint rebooted('B', 3);
  rebooted.radio.receive(request, 3);
  rebooted.radio.receive(oldCommit, 4);  // previous boot's ticket
  assert(rebooted.calls == 0);
  interrupted.b.radio.receive(oldCommit, 4000);  // expired offer
  assert(interrupted.b.calls == 0);
  interrupted.a.radio.tick(7000);
  assert(!std::strcmp(interrupted.a.radio.status(), "TIMEOUT"));

  auto newer = room.commit(AC_STATUS);
  a.radio.receive(b.sent, ++room.t); // delayed challenge has no effect here
  b.radio.receive(commit, ++room.t); // earlier delta cannot move the setpoint
  assert(b.calls == calls+1);
  room.finish(newer);
  assert(!std::strcmp(a.radio.status(), "STATUS") && a.radio.setpoint() == 29);
  for (int power : {AC_OFF, AC_ON}) {
    const int before = b.calls;
    auto packet = room.commit(power);
    b.radio.receive(packet, ++room.t);
    b.radio.tick(++room.t);
    // Discard the first IR completion for each power command.
    room.t += 750;
    a.radio.tick(room.t);
    b.radio.receive(a.sent, ++room.t);
    a.radio.receive(b.sent, ++room.t);
    assert(b.calls == before + 1);
    int expectedPoint = power == AC_OFF ? -1 : 29;
    assert(!std::strcmp(a.radio.status(),"IR SENT") && a.radio.setpoint() == expectedPoint);
    room.finish(room.commit(AC_STATUS));
    assert(!std::strcmp(a.radio.status(),"STATUS") && a.radio.setpoint() == expectedPoint);
  }
}
#endif
