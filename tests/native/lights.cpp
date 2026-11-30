#include "app/finale_radio.h"
#include "common/sim_medium.h"
#include "display/oled_ui_finale.h"
#include "link/receive_pipeline.h"
#include "polyglot/messages.h"
#include "polyglot/wiz_connection.h"
#include <cassert>
#include <string>

using namespace drivelink;
using namespace polyglot;
namespace wire = protocol::lights;
constexpr uint32_t epoch = 0x01020304;
constexpr uint64_t base = uint64_t{epoch} << 32;
using Stage = LightStage;
uint32_t zeroRandom() { return 0; }

struct Services : LightServices {
  uint64_t counter = base;
  bool healthy = true, ready = true;
  SavePoll save = SavePoll::Verified;
  BulbPoll bulb = BulbPoll::AllConfirmed;
  uint64_t saving = 0, acting = 0;
  unsigned saves = 0, actions = 0, stops = 0;
  bool on = false;
  std::vector<Stage> history;
  bool storageHealthy() const override { return healthy; }
  bool bulbsReady() const override { return ready; }
  bool nextId(uint64_t& id) override { id = ++counter; return true; }
  bool startSave(uint64_t id) override { saving = id; ++saves; return true; }
  SavePoll pollSave(uint64_t id) override { assert(id == saving); return save; }
  bool startBulbs(uint64_t id, bool state, uint32_t) override {
    assert(!acting);
    ++actions;
    acting = id;
    on = state;
    return true;
  }
  BulbPoll pollBulbs(uint64_t id, uint32_t) override { assert(id == acting); return bulb; }
  void stopBulbs(uint64_t id) override { assert(id == acting); acting = 0; ++stops; }
  void progress(const LightProgress& e) override { history.push_back(e.stage); }
};

struct Node {
  sim::Radio radio;
  link::DutyCycleLimiter duty{3600000, 20};
  link::PowerControl apc{{-9, 0, 0, 10, 3, 3, -7.5, -121, 1}};
  link::PeerTable peers{30000, 300000};
  link::ReceivePipeline pipeline;
  link::LinkManager link;
  Services service;
  Automation app{link, service};
  bool dropAck = false, dropResult = false;
  Node(sim::Medium& medium, char role, uint32_t water = 0, uint32_t boot = 0)
      : radio(medium), pipeline(wire::enrolled(role)),
        link({wire::enrolled(role), 1000000, 0, 2000, 20, 200, 10},
             link::defaultMacConfig(wire::enrolled(role)), radio, duty, apc, peers, zeroRandom) {
    link.begin(boot);
    app.begin(boot, epoch, water);
  }
  link::RxOutcome inject(protocol::Packet p, uint32_t now) {
    uint8_t data[protocol::MAX_PACKET_SIZE];
    auto len = protocol::encode(p, data, sizeof(data));
    assert(len);
    protocol::Packet decoded;
    auto r = pipeline.process(data, len, now, decoded);
    if (r.outcome == link::RxOutcome::Accepted) link.onPacket(decoded, {}, now);
    return r.outcome;
  }
  void step(uint32_t now) {
    transport::RxFrame f;
    while (radio.receive(f)) {
      protocol::Packet p;
      assert(protocol::decode(f.data, f.length, p) == protocol::DecodeResult::Ok);
      if (dropAck && p.header.type == protocol::MessageType::Ack) continue;
      if (dropResult && p.header.type == protocol::MessageType::Polyglot && !p.ackRequested()) continue;
      inject(p, f.receivedAtMs);
    }
    app.tick(now);
    link.tick(now);
  }
};

struct Pair {
  sim::Medium medium;
  Node a{medium, 'A'}, b{medium, 'B'};
  uint32_t now = 7000;
  void run(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i, ++now) {
      medium.step(now);
      a.step(now);
      b.step(now);
    }
  }
  uint64_t submit(uint8_t action = 240, uint8_t rule = 1) {
    uint64_t id;
    assert(!a.app.submit(action, rule, now, id));
    return id;
  }
};

protocol::Packet make(LightMessage m, bool fire) {
  auto p = wire::packet(m, fire);
  p.header.senderId = wire::enrolled(fire ? 'A' : 'B');
  p.header.seq = fire ? m.seq : 6;
  p.header.timestampMs = fire ? m.stamp : 8000;
  return p;
}
std::string hexPayload(const protocol::Packet& p) {
  constexpr char alphabet[] = "0123456789abcdef";
  std::string s;
  for (unsigned i = 0; i < p.payloadLength; ++i) {
    s += alphabet[p.payload[i] >> 4];
    s += alphabet[p.payload[i] & 15];
  }
  return s;
}

void vectors(int argc, char** argv) {
  LightMessage m{0x0102030405060708ull, 1, 240, 1, 258};
  LightMessage out;
  auto fire = make(m, true), result = make(m, false);
  assert(hexPayload(fire) == argv[1] && hexPayload(result) == argv[2]);
  assert(wire::decode(fire, wire::enrolled('B'), out) && out.id == m.id && out.seq == 258);
  assert(wire::decode(result, wire::enrolled('A'), out) && out.status == 1 && out.id == m.id && out.seq == 258);
  for (int i = 3; i < argc; ++i) {
    std::string s = argv[i];
    auto p = s.substr(0, 2) == "03" ? fire : result;
    p.payloadLength = s.size()/2;
    for (unsigned j = 0; j < p.payloadLength; ++j) p.payload[j] = std::stoi(s.substr(2*j, 2), nullptr, 16);
    assert(!wire::decode(p, wire::enrolled(p.ackRequested() ? 'B' : 'A'), out));
  }
}

void checkLimits() {
  Pair n;
  uint64_t id = 100;
  assert(std::string(n.a.app.submit(240, 1, 6999, id)) == "unavailable" && id == 0);
  assert(std::string(n.a.app.submit(242, 1, 7000, id)) == "bad_request");
  assert(std::string(n.a.app.submit(240, 33, 7000, id)) == "bad_request");
  assert(std::string(n.b.app.submit(241, 0, 7000, id)) == "unavailable");
  n.a.service.healthy = false;
  assert(std::string(n.a.app.submit(240, 1, 7000, id)) == "store_error");
}

#ifndef POLYGLOT_ONE_NODE
void receiveClock() {
  Pair n;
  auto fire = make({base + 1, 1, 240, 0, 55, 7000}, true);
  transport::RxFrame frame;
  frame.length = protocol::encode(fire, frame.data, sizeof(frame.data));
  assert(frame.length);
  frame.receivedAtMs = n.now + 1;
  n.b.radio.inbox.push_back(frame);
  // The SPI read crosses a millisecond boundary. Use the time before or after
  // the read depending on when the production pump samples its clock.
  auto clock = [&]() { return n.b.radio.inbox.empty() ? frame.receivedAtMs : n.now; };
  finale::pumpRadio(n.b.radio, n.b.pipeline, n.b.link, n.b.app, clock);
  assert(n.b.app.last().stage == Stage::Received && n.b.app.busy());
  ++n.now;
  n.run(500);
  assert(n.b.service.saves == 1 && n.b.service.actions == 1);

  Pair delayed;
  delayed.b.radio.inbox.push_back(frame);
  finale::pumpRadio(delayed.b.radio, delayed.b.pipeline, delayed.b.link, delayed.b.app,
                    [&]() { return frame.receivedAtMs + 150; });
  assert(delayed.b.app.last().stage == Stage::Failed && !delayed.b.service.saves);
}

void latchedRadioDeadlines() {
  Pair n;
  auto fire = make({base + 1, 1, 240, 0, 55, 7000}, true);
  transport::RxFrame frame;
  frame.length = protocol::encode(fire, frame.data, sizeof(frame.data));
  assert(frame.length);
  frame.receivedAtMs = n.now + 150;
  frame.receiptUncertaintyMs = 150;
  n.b.radio.inbox.push_back(frame);
  finale::pumpRadio(n.b.radio, n.b.pipeline, n.b.link, n.b.app,
                    [&]() { return frame.receivedAtMs; });
  n.now = frame.receivedAtMs + 1;
  n.run(500);
  assert(n.b.app.last().stage == Stage::Failed && !n.b.service.saves && !n.b.service.actions);

  Pair straddling;
  straddling.b.app.tick(7000);
  frame.receivedAtMs = 7005;
  frame.receiptUncertaintyMs = 6; // could have arrived at 6999, during quarantine
  straddling.b.radio.inbox.push_back(frame);
  finale::pumpRadio(straddling.b.radio, straddling.b.pipeline, straddling.b.link, straddling.b.app,
                    [&]() { return frame.receivedAtMs; });
  assert(straddling.b.app.last().stage == Stage::Failed && !straddling.b.app.busy());

  Pair wrapped;
  wrapped.b.app.tick(7200);
  frame.receivedAtMs = 5;  // after the millisecond counter wraps on a running node
  frame.receiptUncertaintyMs = 6;
  wrapped.b.radio.inbox.push_back(frame);
  finale::pumpRadio(wrapped.b.radio, wrapped.b.pipeline, wrapped.b.link, wrapped.b.app,
                    [&]() { return frame.receivedAtMs; });
  assert(wrapped.b.app.last().stage == Stage::Received && wrapped.b.app.busy());

  Pair slow;
  slow.b.service.save = SavePoll::Pending;
  slow.b.inject(fire, slow.now);
  while (!slow.b.radio.framesSent && slow.now < 7100) slow.run(1);
  assert(slow.b.radio.framesSent == 1);
  const auto started = slow.now - 1;
  // The virtual radio finishes the ACK on air before the MCU polls TX_DONE.
  while (slow.now < started + 105) slow.medium.step(slow.now++);
  slow.run(2);
  assert(slow.b.service.saves == 1);
  while (slow.now < started + 335) slow.run(1);
  slow.b.service.save = SavePoll::Verified;
  slow.run(10);
  assert(slow.b.app.last().stage == Stage::Failed && slow.b.service.actions == 0);
}

void endToEnd() {
  Pair n;
  auto first = n.submit();
  assert(n.a.service.history.empty());
  uint64_t other;
  assert(std::string(n.a.app.submit(240, 0, n.now, other)) == "busy");
  n.run(600);
  assert(n.b.service.actions == 1 && n.b.service.on && n.b.service.saves == 1);
  assert((n.a.service.history == std::vector<Stage>{Stage::Heard, Stage::Sent, Stage::Delivered, Stage::Confirmed}));
  assert((n.b.service.history == std::vector<Stage>{Stage::Received, Stage::Acting, Stage::Confirmed}));
  auto screen = display::finaleLines({'A', n.a.app.last(), "Ready"});
  assert(std::string(screen.row[5]) == "HEARD SENT DELIVERED");
  assert(std::string(screen.row[4]) == "BULBS ON");
  assert(std::string(screen.row[6]).find("unauthenticated") != std::string::npos);
  link::TxEvent event;
  bool sawFireSize = false, sawResultSize = false;
  while (n.a.link.popEvent(event)) {
    if (event.kind == link::TxEvent::Kind::Transmitted && event.type == protocol::MessageType::Polyglot)
      sawFireSize = event.payloadLength == wire::FIRE_LEN;
  }
  while (n.b.link.popEvent(event)) {
    if (event.kind == link::TxEvent::Kind::Transmitted && event.type == protocol::MessageType::Polyglot)
      sawResultSize = event.payloadLength == wire::RESULT_LEN;
  }
  assert(sawFireSize && sawResultSize);
  auto second = n.submit(241, 0);
  assert(second > first);
  n.run(600);
  assert(n.b.service.actions == 2 && !n.b.service.on);
  assert(n.a.app.last().stage == Stage::Confirmed);
}

void loss() {
  Pair n;
  n.a.dropAck = true;
  n.submit();
  n.run(7000);
  assert(n.b.service.actions == 1 && n.a.app.last().stage == Stage::Confirmed);
  assert((n.a.service.history == std::vector<Stage>{Stage::Heard, Stage::Sent, Stage::Confirmed}));
  n.a.dropResult = true;
  n.submit();
  n.run(7001);
  assert(n.b.service.actions == 2 && n.a.app.last().stage == Stage::Unknown);
  auto screen = display::finaleLines({'A', n.a.app.last(), ""});
  assert(std::string(screen.row[2]) == "UNKNOWN RESULT" && std::string(screen.row[4]) != "BULBS ON");
  n.a.radio.txEnabled = false;
  n.submit();
  n.run(100);
  assert(n.a.app.last().stage == Stage::Failed && n.b.service.actions == 2);
}

void correlation() {
  Pair n;
  n.a.dropAck = n.a.dropResult = true;
  uint64_t id = n.submit();
  n.run(30); // first FIRE on air; a result must cancel retries without releasing the transport early
  auto seq = n.a.app.last().message.seq;
  LightMessage answer{id, 1, 0, wire::Confirmed, seq};
  protocol::Packet ack;
  ack.header.type = protocol::MessageType::Ack;
  ack.header.senderId = 123;
  protocol::writeAckPayload({wire::enrolled('A'), seq, 0, 0}, ack);
  n.a.inject(ack, n.now);
  auto bad = make(answer, false);
  bad.header.senderId = 1;
  assert(n.a.inject(bad, n.now) == link::RxOutcome::Rejected);
  bad = make(answer, false); bad.payload[14] ^= 1; n.a.inject(bad, n.now);
  bad = make(answer, false); bad.payload[12] ^= 8; n.a.inject(bad, n.now);
  bad = make(answer, false); ++bad.payload[2]; n.a.inject(bad, n.now);
  assert(n.a.app.last().stage == Stage::Sent);
  n.a.inject(make(answer, false), n.now);
  assert(n.a.app.last().stage == Stage::Confirmed && n.a.app.busy());
  n.run(500);
  assert(!n.a.app.busy() && n.a.link.macStats().retransmissions == 0);
  n.submit();
  n.run(30);
  n.a.inject(make(answer, false), n.now);
  assert(n.a.app.last().stage == Stage::Sent);
  n.run(6800);
  assert(n.a.app.last().stage == Stage::Sent); // unrelated ACK never matched
  n.run(200);
  assert(n.a.app.last().stage == Stage::Unknown);
}

void receiver() {
  Pair n;
  LightMessage m{base + 1, 1, 240, 0, 5, 6500};
  auto p = make(m, true);
  auto bad = p;
  ++bad.header.senderId; n.b.inject(bad, n.now);
  bad = p; bad.payload[4] = 2; n.b.inject(bad, n.now);
  bad = p; bad.payload[1] = 1; n.b.inject(bad, n.now);
  bad = p; bad.header.flags = 0; n.b.inject(bad, n.now);
  bad = p; ++bad.payload[5]; n.b.inject(bad, n.now);
  bad = p; ++bad.payload[10]; n.b.inject(bad, n.now);
  assert(!n.b.app.busy() && n.b.link.mac().queue().size() == 0);
  n.b.inject(p, n.now);
  n.b.inject(p, n.now);
  bad = p; bad.header.timestampMs++; // same ID but not byte-identical
  auto queued = n.b.link.mac().queue().size();
  n.b.inject(bad, n.now);
  assert(n.b.link.mac().queue().size() == queued);
  auto busy = m;
  busy.id++;
  n.b.inject(make(busy, true), n.now);
  n.run(65);
  assert(n.b.service.saves == 0 && n.b.service.actions == 0);
  n.run(500);
  assert(n.b.service.actions == 1 && n.b.service.saves == 1);
  n.b.inject(p, n.now);
  n.b.inject(make(busy, true), n.now);
  n.run(300);
  assert(n.b.service.actions == 1);
  auto sameSeq = m;
  sameSeq.id += 2;
  n.b.inject(make(sameSeq, true), n.now);
  n.run(400);
  assert(n.b.service.actions == 2);
}

void expiryAndBoot() {
  LightMessage m{base + 1, 1, 240, 0, 77, 7000};
  Pair n;
  n.b.radio.txEnabled = false;
  n.b.inject(make(m, true), n.now);
  n.run(151);
  assert(n.b.app.last().stage == Stage::Failed && n.b.service.actions == 0);
  n.b.radio.txEnabled = true;
  n.b.inject(make(m, true), n.now);
  n.run(600);
  assert(n.b.service.actions == 0 && n.b.service.saves == 0);
  ++m.id;
  n.b.service.ready = false;
  n.b.inject(make(m, true), n.now);
  n.b.service.ready = true;
  n.b.inject(make(m, true), n.now);
  n.run(500);
  assert(n.b.service.actions == 0);
  ++m.id;
  n.b.service.save = SavePoll::Pending;
  n.b.inject(make(m, true), n.now);
  n.run(500);
  n.b.service.save = SavePoll::Verified; // too late; cannot restart
  n.b.inject(make(m, true), n.now);
  n.run(500);
  assert(n.b.service.actions == 0 && n.b.service.saves == 1);

  sim::Medium medium;
  Node restarted(medium, 'B', 3, 15000);
  ++m.id;
  restarted.inject(make(m, true), 21999); // quarantine consumes and rejects
  restarted.inject(make(m, true), 22001);
  m.id = base + 3; // original outcome after reboot is unknown; never issue a definite rejection
  auto queueSize = restarted.link.mac().queue().size();
  restarted.inject(make(m, true), 22002);
  assert(restarted.link.mac().queue().size() == queueSize && restarted.service.actions == 0);
}

void unrelatedAckAndStorage() {
  Pair n;
  // A diagnostic TEXT owes a CONTROL ACK with exactly the same peer and seq.
  // Its TX_DONE cannot release the new FIRE reservation.
  LightMessage m{base + 1, 1, 240, 0, 0, 7000};
  protocol::Packet chat;
  chat.header = {protocol::MessageType::Text, protocol::FLAG_ACK_REQUESTED,
                 wire::enrolled('A'), m.seq, 6000};
  chat.payload[0] = 'x';
  chat.payloadLength = 1;
  n.b.inject(chat, n.now);
  n.b.inject(make(m, true), n.now);
  while (!n.b.link.stats().acksSent) n.run(1);
  assert(n.b.service.saves == 0 && n.b.service.actions == 0);
  n.b.service.save = SavePoll::Error;
  n.run(500);
  assert(n.b.service.actions == 0);
  // If the second ACK took too long then it expired, otherwise save failed.
  assert(n.b.app.last().stage == Stage::Failed);

  Pair another;
  another.submit();
  another.a.service.healthy = false;
  another.run(500);
  assert(another.a.app.last().stage == Stage::Failed && !another.a.radio.framesSent);
}

void dutyExpiry() {
  Pair n;
  // Charge the actual unchanged limiter, then let the ordinary ALERT TTL expire.
  n.a.duty.record(72000000, n.now);
  n.submit();
  n.run(2500);
  assert(n.a.app.last().stage == Stage::Failed && !n.a.radio.framesSent && !n.b.service.actions);
  assert(n.a.link.macStats().expiredByClass[link::classIndex(link::TxClass::Alert)] == 1);
}

void bulbTimeout() {
  Pair n;
  n.b.service.bulb = BulbPoll::Pending;
  n.submit();
  n.run(3500);
  assert(n.b.service.actions == 1 && n.b.service.stops == 1);
  assert(n.b.app.last().message.status == wire::Unconfirmed && n.a.app.last().stage == Stage::Unknown);
}
#else
void localBackup() {
  Pair n;
  n.submit(241, 0);
  n.run(50);
  assert(n.a.service.actions == 1 && !n.a.service.on && !n.b.service.actions && !n.a.radio.framesSent);
  assert((n.a.service.history == std::vector<Stage>{Stage::Heard, Stage::Acting, Stage::Confirmed}));
  auto screen = display::finaleLines({'A', n.a.app.last(), "Ready"});
  assert(std::string(screen.row[0]) == "ONE-NODE BACKUP" && std::string(screen.row[4]) == "BULBS OFF");
  n.a.service.bulb = BulbPoll::Pending;
  n.submit(); n.run(2001);
  assert(n.a.app.last().stage == Stage::Unknown && n.a.service.stops == 2);
}
#endif

void wifiStaysSettled() {
  WizConnection wifi;
  WizConnection::Snapshot net{};
  uint32_t ms = 100;
  const auto now = [&] { return ms; };
  wifi.update(1, 2, ms);
  ms += 1999;
  assert(!wifi.read(now, false, 0, net));
  ++ms;
  assert(wifi.read(now, false, 0, net));
  const auto pinned = net.generation;
  // Continuous association for a whole millis() period, including the old settle interval.
  for (uint32_t time : {UINT32_MAX, 0u, 100u, 2099u}) {
    ms = time;
    assert(wifi.read(now, true, pinned, net));
  }
  ms = UINT32_MAX - 999;
  wifi.update(3, 4, ms);
  ms += 1999;
  assert(!wifi.read(now, false, 0, net));
  ++ms;
  assert(!wifi.read(now, true, pinned, net));
  assert(wifi.read(now, false, 0, net) && net.ip == 3 && net.subnet == 4);
}

int main(int argc, char** argv) {
  wifiStaysSettled();
  vectors(argc, argv);
  checkLimits();
#ifdef POLYGLOT_ONE_NODE
  localBackup();
#else
  receiveClock();
  latchedRadioDeadlines();
  endToEnd();
  loss();
  correlation();
  receiver();
  expiryAndBoot();
  unrelatedAckAndStorage();
  dutyExpiry();
  bulbTimeout();
#endif
}
