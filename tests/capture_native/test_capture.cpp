// Host tests for the real capture, decoding, event and press-gate code.
// Built and run by test_capture_native.py. Uses no hardware.
#include <stdio.h>
#include <string.h>

#include <deque>
#include <string>
#include <vector>

#include "polyglot/capture.h"
#include "polyglot/capture_decode.h"
#include "polyglot/capture_event.h"
#include "polyglot/matcher.h"
#include "polyglot/matcher_gate.h"

using namespace polyglot;

namespace {

int failures = 0;
int checks = 0;

#define CHECK(condition)                                                \
  do {                                                                  \
    ++checks;                                                           \
    if (!(condition)) {                                                 \
      ++failures;                                                       \
      fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, __func__, #condition); \
    }                                                                   \
  } while (0)

const char* const ID_A = "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd";
const char* const ID_B = "0123456789abcdef0123456789abcdef";
const char* const BOOT = "abababababababababababababababab";

using Timings = std::vector<uint32_t>;

// ---- capture engine ----

// Models both the interrupt (ring) and the separate hardware counter.
class FakeSource : public EdgeSource {
 public:
  EdgeRing<2048> ring;
  uint32_t hardware = 0;
  uint32_t secondHardware = 0;
  bool hardwareValid = true;
  bool lineHigh = true;
  bool stable = true;
  unsigned snapshots = 0;

  void edge(uint64_t atUs, bool high) {
    ring.push(atUs, high);
    missedEdge(high);
  }
  // Seen by the hardware counter but not by the interrupt.
  void missedEdge(bool high) {
    hardware = (hardware + 1) % HARDWARE_COUNT_MODULUS;
    secondHardware = (secondHardware + 1) % SECOND_COUNT_MODULUS;
    lineHigh = high;
  }
  bool pop(Edge& out) override { return ring.pop(out); }
  uint32_t dropped() override { return ring.dropped(); }
  EdgeStatus status() override {
    ++snapshots;
    EdgeStatus s;
    s.stable = stable && ring.empty();
    s.seen = ring.seen();
    s.dropped = ring.dropped();
    s.hardwareValid = hardwareValid;
    s.hardware = hardware;
    s.secondHardware = secondHardware;
    s.lineHigh = lineHigh;
    return s;
  }
};

struct Rig {
  FakeSource source;
  CaptureEngine engine;
  uint64_t now = 1000000;

  explicit Rig(bool capable = true, uint32_t seq = 0) : engine(source, seq) {
    engine.begin(now, capable);
    engine.poll(now);
  }
  // Queues the edges for a signal starting now and moves time to its last edge.
  void send(const Timings& timings) {
    bool high = false;
    source.edge(now, high);
    for (uint32_t t : timings) {
      now += t;
      high = !high;
      source.edge(now, high);
    }
  }
  void settle(uint64_t us = 60000) {
    now += us;
    for (int i = 0; i < 64; ++i) engine.poll(now);
  }
  Fence start(const char* id = ID_A) {
    Fence f;
    CHECK(engine.startExperiment(id, now, f) == ExperimentResult::Ok);
    return f;
  }
};

bool holds(const Capture* c, const Timings& expected) {
  return c != nullptr && c->count == expected.size() &&
         memcmp(c->timings, expected.data(), expected.size() * sizeof(uint32_t)) == 0;
}

void testCaptureBoundary() {
  Rig r;
  CHECK(r.engine.receiverIdle());
  const uint64_t startMs = r.now / 1000;
  r.send({500, 600, 700});
  const uint64_t lastEdge = r.now;
  r.engine.poll(lastEdge + CAPTURE_IDLE_US - 1);
  CHECK(r.engine.queued() == 0);
  CHECK(!r.engine.receiverIdle());
  r.engine.poll(lastEdge + CAPTURE_IDLE_US);
  CHECK(holds(r.engine.front(), {500, 600, 700}));
  CHECK(r.engine.receiverIdle());
  const Capture* c = r.engine.front();
  CHECK(c->startMs == startMs && c->endMs == lastEdge / 1000);
  CHECK(!c->inExperiment && !c->overflow && !c->captureLoss);
  r.engine.popFront();
  CHECK(r.engine.front() == nullptr);
  r.engine.popFront();  // harmless when empty
  CHECK(r.engine.queued() == 0);
}

void testGapAroundIdleLimit() {
  Rig below;
  below.send({500, CAPTURE_IDLE_US - 1, 500});
  below.settle();
  CHECK(below.engine.queued() == 1);
  CHECK(holds(below.engine.front(), {500, CAPTURE_IDLE_US - 1, 500}));

  // The loop doesn't poll until both signals are over. The split must be the same.
  Rig at;
  at.send({500, CAPTURE_IDLE_US, 600});
  at.settle();
  CHECK(at.engine.queued() == 2);
  CHECK(holds(at.engine.front(), {500}));
  at.engine.popFront();
  CHECK(holds(at.engine.front(), {600}));
}

void testPollIsBounded() {
  Rig r;
  r.source.snapshots = 0;
  r.engine.poll(r.now);
  CHECK(r.source.snapshots == 1);  // one full hardware audit per idle poll
  r.send(Timings(301, 500));
  r.now += 60000;
  r.engine.poll(r.now);
  CHECK(r.source.snapshots == 1);  // draining a full batch only needs the drop counter
  CHECK(r.engine.queued() == 0);
  CHECK(!r.engine.receiverIdle());
  size_t polls = 1;
  while (r.engine.queued() == 0 && polls < 20) {
    r.engine.poll(r.now);
    ++polls;
  }
  CHECK(polls == 302 / MAX_EDGES_PER_POLL + 1);
  CHECK(holds(r.engine.front(), Timings(301, 500)));
}

void testSequenceAndFences() {
  Rig r;
  const Fence begin = r.start();
  CHECK(begin.seq == 0 && begin.receiverIdle && !begin.captureLoss);
  CHECK(begin.nowMs == r.now / 1000);
  // Every signal gets a number: noise, unknown signals and identical repeats.
  const Timings signals[] = {{80}, {500, 500, 500}, {500, 500, 500}};
  for (const Timings& s : signals) {
    r.now += 100000;
    r.send(s);
    r.settle();
  }
  CHECK(r.engine.queued() == 3);
  CHECK(r.engine.pendingThrough(1));
  CHECK(!r.engine.pendingThrough(0));
  const Fence mid = r.engine.fence(r.now);
  CHECK(mid.seq == 3 && mid.receiverIdle && !mid.captureLoss);
  for (uint32_t seq = 1; seq <= 3; ++seq) {
    const Capture* c = r.engine.front();
    CHECK(c != nullptr && c->inExperiment && c->seq == seq);
    CHECK(c->startMs >= begin.nowMs && c->endMs <= mid.nowMs);
    r.engine.popFront();
  }
  CHECK(!r.engine.pendingThrough(mid.seq));

  Fence f;
  CHECK(r.engine.startExperiment(ID_B, r.now, f) == ExperimentResult::Busy);
  CHECK(r.engine.stopExperiment(ID_B, r.now, f) == ExperimentResult::BadId);
  r.send({500, 500, 500});
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) == ExperimentResult::Pending);
  CHECK(r.engine.experimentActive());
  r.settle();
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) == ExperimentResult::Ok);
  CHECK(f.seq == 4 && f.receiverIdle && !f.captureLoss);
  CHECK(r.engine.pendingThrough(f.seq));
  CHECK(strcmp(r.engine.experimentId(), ID_A) == 0);
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) == ExperimentResult::BadId);
  // Captures from the old experiment must be sent before a new one starts.
  CHECK(r.engine.startExperiment(ID_B, r.now, f) == ExperimentResult::Busy);
  r.engine.popFront();

  // Signals outside an experiment don't use numbers, and numbering then continues.
  r.send({500});
  r.settle();
  CHECK(r.engine.front() != nullptr && !r.engine.front()->inExperiment);
  r.engine.popFront();
  CHECK(r.start(ID_B).seq == 4);
}

void testStartRequirements() {
  Fence f;
  Rig unaudited(false);
  CHECK(unaudited.engine.receiverIdle());
  CHECK(unaudited.engine.startExperiment(ID_A, unaudited.now, f) == ExperimentResult::Unavailable);
  unaudited.send({500, 600, 700});  // normal captures still work
  unaudited.settle();
  CHECK(holds(unaudited.engine.front(), {500, 600, 700}));
  CHECK(!unaudited.engine.front()->captureLoss);

  Rig r;
  CHECK(r.engine.startExperiment(nullptr, r.now, f) == ExperimentResult::BadId);
  CHECK(r.engine.startExperiment("cd", r.now, f) == ExperimentResult::BadId);
  CHECK(r.engine.startExperiment("CDcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", r.now, f) ==
        ExperimentResult::BadId);
  r.send({500});
  CHECK(r.engine.startExperiment(ID_A, r.now, f) == ExperimentResult::Busy);
  r.settle();
  CHECK(r.engine.startExperiment(ID_A, r.now, f) == ExperimentResult::Busy);  // still queued
  r.engine.popFront();
  r.source.stable = false;
  CHECK(r.engine.startExperiment(ID_A, r.now, f) == ExperimentResult::Busy);
  r.source.stable = true;
  r.start();
}

void testOverflow() {
  Rig exact;
  exact.start();
  exact.send(Timings(MAX_TIMINGS, 300));
  exact.settle();
  CHECK(exact.engine.front() != nullptr);
  CHECK(exact.engine.front()->count == MAX_TIMINGS && !exact.engine.front()->overflow);
  CHECK(!exact.engine.captureLoss());

  Rig over;
  over.start();
  over.send(Timings(MAX_TIMINGS + 2, 300));
  over.settle();
  const Capture* c = over.engine.front();
  CHECK(c != nullptr && c->count == MAX_TIMINGS && c->overflow && c->captureLoss && c->seq == 1);
  CHECK(c->endMs == (over.now - 60000) / 1000);  // the real end, not the truncation point
  CHECK(over.engine.captureLoss());
  over.engine.popFront();
  // A clean signal afterwards doesn't clear the loss.
  over.send({500});
  over.settle();
  CHECK(over.engine.front()->captureLoss && !over.engine.front()->overflow);
  CHECK(over.engine.fence(over.now).captureLoss);

  Rig normal;  // outside an experiment, the flag alone is enough
  normal.send(Timings(MAX_TIMINGS + 2, 300));
  normal.settle();
  CHECK(normal.engine.front()->overflow && !normal.engine.captureLoss());
}

void testQueueFull() {
  Rig r;
  r.start();
  for (uint32_t i = 0; i < CAPTURE_QUEUE; ++i) {
    r.send({500 + i});
    r.settle();
  }
  CHECK(r.engine.queued() == CAPTURE_QUEUE && !r.engine.captureLoss());
  r.send({900});
  r.settle();
  CHECK(r.engine.queued() == CAPTURE_QUEUE);
  CHECK(r.engine.captureLoss());
  CHECK(r.engine.seq() == CAPTURE_QUEUE + 1);  // the lost signal still used a number
  // The queued captures weren't overwritten.
  for (uint32_t i = 0; i < CAPTURE_QUEUE; ++i) {
    CHECK(holds(r.engine.front(), {500 + i}) && r.engine.front()->seq == i + 1);
    r.engine.popFront();
  }
  r.send({700});
  r.settle();
  CHECK(r.engine.front()->seq == CAPTURE_QUEUE + 2 && r.engine.front()->captureLoss);
}

void testPopDuringCapture() {
  Rig r;
  r.send({500, 600, 700});
  r.settle();
  const Capture* first = r.engine.front();
  r.source.edge(r.now, false);
  r.engine.poll(r.now);
  CHECK(holds(first, {500, 600, 700}));  // not overwritten by the capture in progress
  r.engine.popFront();
  r.now += 800;
  r.source.edge(r.now, true);
  r.settle();
  CHECK(holds(r.engine.front(), {800}));
}

void testRingOverflow() {
  Rig r;
  r.start();
  const uint32_t before = r.engine.lossEvents();
  r.send(Timings(2101, 100));  // more edges than the ring holds
  CHECK(r.source.ring.dropped() > 0);
  r.settle();
  CHECK(r.engine.captureLoss() && r.engine.lossEvents() > before);
  CHECK(r.engine.front() != nullptr && r.engine.front()->captureLoss);
  // It stays latched until a new experiment starts with a verified-idle receiver.
  r.now += 5000000;
  r.settle();
  CHECK(r.engine.captureLoss());
  while (r.engine.front() != nullptr) r.engine.popFront();
  Fence f;
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) != ExperimentResult::BadId);
}

void testMissedEdges() {
  // The interrupt missed a whole pulse between signals. Only the hardware count shows it.
  Rig pair;
  pair.start();
  pair.source.missedEdge(false);
  pair.source.missedEdge(true);
  pair.engine.poll(pair.now);
  CHECK(!pair.engine.receiverIdle() && !pair.engine.captureLoss());  // may just be pending
  pair.engine.poll(pair.now + AUDIT_SETTLE_US - 1);
  CHECK(!pair.engine.captureLoss());
  pair.engine.poll(pair.now + AUDIT_SETTLE_US);
  CHECK(pair.engine.captureLoss());
  CHECK(pair.engine.seq() == 0);
  pair.engine.poll(pair.now + AUDIT_SETTLE_US + 1);
  CHECK(pair.engine.receiverIdle() && pair.engine.captureLoss());  // idle again, still lost

  // A complete revolution of the first peripheral is visible to the second.
  Rig revolution;
  revolution.start();
  for (uint32_t i = 0; i < HARDWARE_COUNT_MODULUS; ++i) revolution.source.missedEdge(i % 2 != 0);
  CHECK(revolution.source.hardware == 0 && revolution.source.secondHardware != 0);
  revolution.engine.poll(revolution.now);
  CHECK(!revolution.engine.fence(revolution.now + AUDIT_SETTLE_US).receiverIdle);
  CHECK(revolution.engine.captureLoss());

  // Even matching counts are ambiguous after a sufficiently long unaudited interval.
  Rig stalled;
  stalled.start();
  stalled.source.stable = false;  // an in-flight capture cannot postpone invalidation
  CHECK(stalled.engine.fence(stalled.now + MAX_COUNTER_AUDIT_US + 1).captureLoss);

  // A late interrupt isn't a loss.
  Rig late;
  late.start();
  late.source.missedEdge(false);
  late.engine.poll(late.now);
  late.source.ring.push(late.now, false);
  late.now += 500;
  late.source.edge(late.now, true);
  late.settle();
  CHECK(!late.engine.captureLoss() && late.engine.receiverIdle());
  CHECK(holds(late.engine.front(), {500}));

  // Two edges merged into one interrupt, so the level doesn't alternate.
  Rig merged;
  merged.start();
  merged.source.edge(merged.now, false);
  merged.source.edge(merged.now + 500, true);
  merged.source.missedEdge(false);
  merged.source.edge(merged.now + 1500, true);
  merged.now += 1500;
  merged.settle();
  CHECK(merged.engine.captureLoss());
  const Capture* c = merged.engine.front();
  CHECK(c != nullptr && c->overflow && c->captureLoss && c->seq == 1);
  CHECK(holds(c, {500}));

  // The first edge was missed, so there's nothing to report, but the number is used.
  Rig first;
  first.start();
  first.source.missedEdge(false);
  first.source.edge(first.now + 500, true);
  first.now += 500;
  first.settle();
  CHECK(first.engine.queued() == 0 && first.engine.seq() == 1 && first.engine.captureLoss());

  // Two edges with the same timestamp: zero isn't a valid timing.
  Rig zero;
  zero.start();
  zero.source.edge(zero.now, false);
  zero.source.edge(zero.now, true);
  zero.settle();
  CHECK(zero.engine.queued() == 0 && zero.engine.seq() == 1 && zero.engine.captureLoss());
}

void testLineStuckLow() {
  Rig r;
  r.start();
  r.source.missedEdge(false);  // the line goes low and no interrupt arrives
  r.engine.poll(r.now);
  r.now += AUDIT_SETTLE_US;
  r.engine.poll(r.now);
  const uint32_t events = r.engine.lossEvents();
  CHECK(r.engine.captureLoss());
  for (int i = 0; i < 100; ++i) {
    r.now += 10000;
    r.engine.poll(r.now);
  }
  CHECK(!r.engine.receiverIdle());
  CHECK(r.engine.lossEvents() == events);  // one report, not one per poll
  Fence f;
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) == ExperimentResult::Pending);
  CHECK(r.engine.abortExperiment(ID_B, r.now, f) == ExperimentResult::BadId);
  CHECK(r.engine.abortExperiment(ID_A, r.now, f) == ExperimentResult::Ok);
  CHECK(f.captureLoss && !f.receiverIdle && !r.engine.experimentActive());
  CHECK(r.engine.startExperiment(ID_B, r.now, f) == ExperimentResult::Busy);
  r.source.edge(r.now, true);
  r.settle();
  CHECK(r.engine.receiverIdle() && r.engine.queued() == 0);
  CHECK(!r.start(ID_B).captureLoss);

  FakeSource low;
  low.lineHigh = false;
  CaptureEngine engine(low);
  engine.begin(1000, true);
  engine.poll(2000000);
  CHECK(!engine.receiverIdle() && engine.captureLoss());
}

void testUnavailableAndCounterLoss() {
  Rig r;
  r.start();
  r.engine.noteUnavailable();
  r.settle();
  CHECK(r.engine.receiverIdle() && r.engine.captureLoss());

  Rig gone;
  gone.start();
  gone.source.hardwareValid = false;
  gone.engine.poll(gone.now);
  gone.engine.poll(gone.now + AUDIT_SETTLE_US);
  CHECK(gone.engine.captureLoss() && !gone.engine.capable());

  // The hardware counter wraps, and the two counts must still agree.
  Rig wrap;
  wrap.start();
  for (int i = 0; i < 100; ++i) {
    wrap.send(Timings(901, 100));
    wrap.settle();
    wrap.engine.popFront();
  }
  CHECK(wrap.source.ring.seen() > 3 * HARDWARE_COUNT_MODULUS);
  CHECK(!wrap.engine.captureLoss() && wrap.engine.seq() == 100);
}

void testSequenceExhaustion() {
  Rig r(true, UINT32_MAX - 1);
  r.start();
  r.send({500});
  r.settle();
  CHECK(r.engine.front() != nullptr && r.engine.front()->seq == UINT32_MAX);
  CHECK(!r.engine.captureLoss());
  r.engine.popFront();
  r.send({500});
  r.settle();
  CHECK(r.engine.queued() == 0 && r.engine.seq() == UINT32_MAX && r.engine.captureLoss());
  Fence f;
  CHECK(r.engine.stopExperiment(ID_A, r.now, f) == ExperimentResult::Ok);
  CHECK(r.engine.startExperiment(ID_B, r.now, f) == ExperimentResult::Unavailable);
}

// ---- exact codes ----

Timings pulseDistance(uint32_t hm, uint32_t hs, uint32_t mark, uint32_t zero, uint32_t one,
                      uint64_t value, int bits) {
  Timings t{hm, hs};
  for (int i = bits - 1; i >= 0; --i) {
    t.push_back(mark);
    t.push_back((value >> i) & 1 ? one : zero);
  }
  t.push_back(mark);
  return t;
}

Timings nec(uint64_t value) { return pulseDistance(9000, 4500, 560, 560, 1690, value, 32); }

Timings sony(uint64_t value, int bits) {
  Timings t{2400};
  for (int i = bits - 1; i >= 0; --i) {
    t.push_back(600);
    t.push_back((value >> i) & 1 ? 1200 : 600);
  }
  return t;
}

Timings join(const Timings& a, uint32_t gap, const Timings& b) {
  Timings t = a;
  t.push_back(gap);
  t.insert(t.end(), b.begin(), b.end());
  return t;
}

const Timings NEC_REPEAT{9000, 2250, 560};
constexpr uint64_t NEC_VALUE = 0x20DF10EF;

DecodeResult decode(const Timings& t, bool overflow = false) {
  return decodeExact(t.data(), t.size(), overflow);
}

bool decodesTo(const Timings& t, const char* proto, int bits, uint64_t value) {
  const DecodeResult r = decode(t);
  return r.kind == DecodeKind::Code && strcmp(r.code.proto, proto) == 0 && r.code.bits == bits &&
         r.code.value == value && codeValid(r.code);
}

void testDecoding() {
  CHECK(decodesTo(nec(NEC_VALUE), "NEC", 32, NEC_VALUE));
  CHECK(decodesTo(pulseDistance(4500, 4500, 560, 560, 1690, 0xE0E040BF, 32), "SAMSUNG", 32,
                  0xE0E040BF));
  CHECK(decodesTo(pulseDistance(8500, 4250, 550, 550, 1600, 0x8800347, 28), "LG", 28, 0x8800347));
  CHECK(decodesTo(pulseDistance(3456, 1728, 432, 432, 1296, 0x40040100BCBDULL, 48), "PANASONIC",
                  48, 0x40040100BCBDULL));
  CHECK(decodesTo(join(sony(0xA90, 12), 25000, sony(0xA90, 12)), "SONY", 12, 0xA90));
  CHECK(decodesTo(join(sony(0x5400, 15), 20000, sony(0x5400, 15)), "SONY", 15, 0x5400));
  CHECK(decodesTo(join(sony(0xA8B47, 20), 12000, sony(0xA8B47, 20)), "SONY", 20, 0xA8B47));

  // Receiver bias: marks 80 us longer and spaces 80 us shorter.
  for (Timings t : {nec(NEC_VALUE), join(sony(0xA90, 12), 25000, sony(0xA90, 12))}) {
    const DecodeResult clean = decode(t);
    for (size_t i = 0; i < t.size(); ++i) t[i] = i % 2 == 0 ? t[i] + 80 : t[i] - 80;
    const DecodeResult biased = decode(t);
    CHECK(biased.kind == DecodeKind::Code && sameCode(clean.code, biased.code));
  }

  CHECK(decodesTo(join(nec(NEC_VALUE), 40000, NEC_REPEAT), "NEC", 32, NEC_VALUE));
  CHECK(decode(NEC_REPEAT).kind == DecodeKind::RepeatMarker);
  CHECK(decode(join(NEC_REPEAT, 40000, NEC_REPEAT)).kind == DecodeKind::RepeatMarker);
}

void testDecodingRejects() {
  const Timings good = nec(NEC_VALUE);
  CHECK(decode(good, true).kind == DecodeKind::None);
  CHECK(decodeExact(nullptr, 3, false).kind == DecodeKind::None);
  CHECK(decode({}).kind == DecodeKind::None);
  for (size_t n = 0; n < good.size(); ++n) {
    CHECK(decode(Timings(good.begin(), good.begin() + static_cast<long>(n))).kind ==
          DecodeKind::None);
  }
  Timings middle = good;
  middle[3] = 1000;  // between a zero and a one
  CHECK(decode(middle).kind == DecodeKind::None);
  CHECK(decode(nec(NEC_VALUE ^ 1)).kind == DecodeKind::None);  // complement check
  CHECK(decode(pulseDistance(4500, 4500, 560, 560, 1690, 0xE0E140BF, 32)).kind == DecodeKind::None);
  CHECK(decode(pulseDistance(8500, 4250, 550, 550, 1600, 0x8800348, 28)).kind == DecodeKind::None);
  CHECK(decode(pulseDistance(3456, 1728, 432, 432, 1296, 0x40040100BCBCULL, 48)).kind ==
        DecodeKind::None);
  // Mixed content is never reduced to its first frame.
  CHECK(decode(join(good, 40000, nec(0x20DF40BF))).kind == DecodeKind::None);
  CHECK(decode(join(good, 40000, {500, 500, 500})).kind == DecodeKind::None);
  CHECK(decode(join(NEC_REPEAT, 40000, good)).kind == DecodeKind::None);
  // Sony has no check bits, so one frame isn't enough and frames must agree.
  CHECK(decode(sony(0xA90, 12)).kind == DecodeKind::None);
  CHECK(decode(join(sony(0xA90, 12), 25000, sony(0xA91, 12))).kind == DecodeKind::None);

  DecodedCode code;
  CHECK(!codeValid(code));
  strcpy(code.proto, "UNKNOWN");
  code.bits = 32;
  CHECK(!codeValid(code));
  strcpy(code.proto, "SONY");
  code.bits = 13;
  CHECK(!codeValid(code));
  code.bits = 12;
  code.value = 0x1000;
  CHECK(!codeValid(code));
  code.value = 0xFFF;
  CHECK(codeValid(code));
  memset(code.proto, 'A', sizeof(code.proto));  // not terminated
  CHECK(!codeValid(code));
}

// ---- events ----

std::string encode(const Capture& c, size_t chunk) {
  RawEventEncoder e;
  std::string line;
  if (!e.begin(c, BOOT, ID_A)) return line;
  CHECK(!e.begin(c, BOOT, ID_A));  // can't restart in the middle of a line
  std::vector<char> buffer(chunk);
  while (e.busy()) {
    CHECK(e.read(buffer.data(), 0) == 0);
    const size_t n = e.read(buffer.data(), chunk);
    CHECK(n > 0 && n <= chunk);
    if (n == 0) break;
    line.append(buffer.data(), n);
  }
  CHECK(e.read(buffer.data(), chunk) == 0);
  return line;
}

void testEvents(bool print) {
  static Capture c;
  c.inExperiment = true;
  c.seq = 1;
  c.startMs = 9300;
  c.endMs = 9305;
  c.count = 3;
  c.timings[0] = c.timings[1] = c.timings[2] = 500;
  const std::string small = encode(c, 1);
  CHECK(small == encode(c, 7) && small == encode(c, 4096));

  DecodedCode code;
  strcpy(code.proto, "SONY");
  code.bits = 12;
  code.value = 0xA90;
  char value[20];
  CHECK(formatCodeValue(code, value, sizeof(value)) == 5 && strcmp(value, "0xA90") == 0);
  CHECK(formatCodeValue(code, value, 5) == 0);
  char rx[256];
  char rxSeq[256];
  char loss[256];
  CHECK(encodeRxEvent(c, code, true, rxSeq, sizeof(rxSeq)) > 0);
  CHECK(encodeRxEvent(c, code, true, rxSeq, 40) == 0 && rxSeq[0] == '\0');
  CHECK(encodeRxEvent(c, code, true, rxSeq, sizeof(rxSeq)) > 0);
  CHECK(encodeRxEvent(c, DecodedCode{}, false, rx, sizeof(rx)) == 0);
  c.inExperiment = false;
  CHECK(encodeRxEvent(c, code, false, rx, sizeof(rx)) > 0);
  CHECK(encodeCaptureLossEvent(loss, sizeof(loss)) > 0);
  CHECK(encode(c, 64).empty());  // raw events exist only in experiments

  c.inExperiment = true;
  RawEventEncoder bad;
  CHECK(!bad.begin(c, "short", ID_A) && !bad.begin(c, BOOT, nullptr) && !bad.busy());

  // The longest possible line must stay inside the limit.
  c.seq = UINT32_MAX;
  c.startMs = c.endMs = 9007199254740991ULL;
  c.count = MAX_TIMINGS;
  for (uint32_t& t : c.timings) t = UINT32_MAX;
  const std::string large = encode(c, 64);
  CHECK(large.size() > 11000 && large.size() <= MAX_EVENT_LINE);
  if (print) printf("%s%s%s%s%s", small.c_str(), rx, rxSeq, loss, large.c_str());
}

// ---- matcher and press gate ----

void put(std::vector<uint8_t>& out, uint32_t v, int bytes) {
  for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

// A matcher whose profile is NEC timing, so one press can match both kinds of trigger.
std::vector<uint8_t> necMatcher(int16_t temperature, uint32_t value) {
  std::vector<uint8_t> d{'P', 'G', 'M', 1, 1};
  for (uint32_t v : {400u, 700u, 400u, 700u, 1500u, 1900u, 5000u, 40000u}) put(d, v, 4);
  put(d, 32, 2);
  d.push_back(3);
  for (uint32_t v : {8000u, 10000u, 4000u, 5000u}) put(d, v, 4);
  d.push_back(1);
  put(d, static_cast<uint16_t>(temperature), 2);
  put(d, value, 4);
  return d;
}

void testMatcherLimits() {
  // The largest allowed matcher is exactly 1246 bytes: 8 parts, 16 rows and 512 bits.
  std::vector<uint8_t> d{'P', 'G', 'M', 1, 8};
  for (uint32_t v : {400u, 700u, 400u, 700u, 1500u, 1900u, 5000u, 40000u}) put(d, v, 4);
  std::vector<uint8_t> tooLong = d;
  for (int i = 0; i < 8; ++i) {
    put(d, i < 7 ? 1 : 505, 2);
    d.push_back(2);
    for (int j = 0; j < 16; ++j) d.push_back(0);
  }
  d.push_back(16);
  for (int row = 0; row < 16; ++row) {
    put(d, static_cast<uint16_t>(row - 8), 2);
    for (int j = 0; j < 63; ++j) d.push_back(0);
    d.push_back(static_cast<uint8_t>(row));
  }
  CHECK(d.size() == MAX_MATCHER_BYTES);
  static Matcher m;
  // 512 bits, 8 stops and 7 gaps need 1039 timings, more than a capture can hold.
  CHECK(!parseMatcher(d.data(), d.size(), m) && m.rowCount == 0);
  CHECK(!parseMatcher(nullptr, 10, m) && !parseMatcher(d.data(), 0, m));
  d.push_back(0);
  CHECK(!parseMatcher(d.data(), d.size(), m));

  // Negative temperatures, and a failed parse that clears an older result.
  const std::vector<uint8_t> cold = necMatcher(-5, 1);
  CHECK(parseMatcher(cold.data(), cold.size(), m) && m.temperatures[0] == -5);
  CHECK(!parseMatcher(cold.data(), cold.size() - 1, m) && m.rowCount == 0);
  int16_t temperature = 0;
  const Timings t = nec(1);
  CHECK(!matchTemperature(m, t.data(), t.size(), false, temperature));
}

struct GateRig {
  TriggerTable table;
  DecodedCode code;
  Matcher matchers[2];
  PressGate gate;
  Capture capture;
  std::vector<RuleRef> rules;

  GateRig() {
    strcpy(code.proto, "NEC");
    code.bits = 32;
    code.value = NEC_VALUE;
    table.generation = 7;
    gate.begin(0);
  }
  void useCode() { table.codes[0] = &code; }
  void useMatcher(size_t slot, int16_t temperature) {
    const std::vector<uint8_t> d = necMatcher(temperature, static_cast<uint32_t>(NEC_VALUE));
    CHECK(parseMatcher(d.data(), d.size(), matchers[slot]));
    table.matchers[slot] = &matchers[slot];
  }
  PressReport press(const Timings& t, uint64_t startMs, uint64_t endMs) {
    capture.startMs = startMs;
    capture.endMs = endMs;
    capture.count = static_cast<uint16_t>(t.size());
    memcpy(capture.timings, t.data(), t.size() * sizeof(uint32_t));
    return gate.observe(analyse(capture, table));
  }
  uint8_t poll(uint64_t nowMs, bool quiet = true) {
    return gate.poll(nowMs, quiet, table.generation, rules.data(), rules.size());
  }
  // Polls many times and counts actions.
  int actions(uint64_t fromMs, uint64_t toMs) {
    int n = 0;
    for (uint64_t t = fromMs; t <= toMs; t += 5) n += poll(t) != 0;
    return n;
  }
};

void testGateTiming() {
  GateRig g;
  g.useCode();
  g.rules = {{4, 1, true}};
  const PressReport report = g.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(report.hasCode && !report.repeat && sameCode(report.code, g.code));
  CHECK(g.poll(1769) == 0);
  CHECK(g.poll(1770, false) == 0);  // the receiver isn't quiet yet
  CHECK(g.poll(1770) == 4);
  CHECK(g.actions(1771, 5000) == 0);

  // 699 ms apart is one press. 700 ms apart is two.
  g.press(nec(NEC_VALUE), 10000, 10070);
  CHECK(g.press(nec(NEC_VALUE), 10769, 10839).repeat);
  CHECK(g.actions(10839, 15000) == 1);
  g.press(nec(NEC_VALUE), 20000, 20070);
  CHECK(!g.press(nec(NEC_VALUE), 20770, 20840).repeat);
  CHECK(g.poll(20840) == 4);  // the first press, decided when the second one arrived
  CHECK(g.actions(20841, 25000) == 1);

  // Held for five seconds: one action, and only after release.
  g.press(nec(NEC_VALUE), 30000, 30070);
  for (uint64_t t = 30108; t < 35000; t += 108) {
    CHECK(g.poll(t) == 0);
    const PressReport held = g.press(NEC_REPEAT, t, t + 12);
    CHECK(held.repeat && sameCode(held.code, g.code));
  }
  CHECK(g.actions(35000, 40000) == 1);

  // Boot: nothing within 700 ms can trigger, and a later press can.
  GateRig boot;
  boot.useCode();
  boot.rules = {{4, 1, true}};
  boot.gate.begin(1000);
  boot.press(nec(NEC_VALUE), 1699, 1769);
  CHECK(boot.actions(1769, 4000) == 0);
  boot.press(nec(NEC_VALUE), 4000, 4070);
  CHECK(boot.actions(4070, 6000) == 1);
}

void testGateOverlap() {
  // One press matches an exact code and a matcher. Only the lowest enabled rule runs.
  GateRig g;
  g.useCode();
  g.useMatcher(0, 22);
  g.rules = {{9, 1, true}, {3, 33, true}, {5, 1, true}};
  g.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(g.poll(2000) == 3);
  CHECK(g.actions(2001, 5000) == 0);
  g.rules[1].enabled = false;
  g.press(nec(NEC_VALUE), 10000, 10070);
  CHECK(g.poll(11000) == 5);

  // Exact triggers work with no matcher loaded, and matchers work with no codes.
  GateRig exact;
  exact.useCode();
  exact.rules = {{1, 33, true}, {2, 1, true}};
  exact.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(exact.poll(2000) == 2);
  GateRig matcher;
  matcher.useMatcher(1, 22);
  matcher.rules = {{1, 1, true}, {2, 34, true}};
  matcher.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(matcher.poll(2000) == 2);

  // Matchers that disagree about the temperature cancel out. The exact code still works.
  GateRig clash;
  clash.useCode();
  clash.useMatcher(0, 22);
  clash.useMatcher(1, 24);
  clash.rules = {{1, 33, true}, {2, 34, true}, {3, 1, true}};
  clash.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(clash.poll(2000) == 3);

  // A NEC repeat marker continues a button press, but it isn't the matcher's signal.
  GateRig marker;
  marker.useCode();
  marker.useMatcher(0, 22);
  marker.rules = {{1, 33, true}, {2, 1, true}};
  marker.press(nec(NEC_VALUE), 1000, 1070);
  marker.press(NEC_REPEAT, 1108, 1120);
  CHECK(marker.poll(2000) == 2);

  // Rules that point at nothing, or at impossible slots, never run.
  GateRig none;
  none.useCode();
  none.rules = {{1, 0, true}, {2, 37, true}, {3, 240, true}, {4, 2, true}, {0, 1, true}};
  none.press(nec(NEC_VALUE), 1000, 1070);
  CHECK(none.poll(2000) == 0);
  none.press(nec(NEC_VALUE), 5000, 5070);
  CHECK(none.gate.poll(6000, true, none.table.generation, nullptr, 0) == 0);
}

void testGateRefuses() {
  const Timings good = nec(NEC_VALUE);
  auto fresh = [](GateRig& g) {
    g.useCode();
    g.useMatcher(0, 22);
    g.rules = {{1, 1, true}, {2, 33, true}};
  };
  {
    GateRig g;  // a different signal follows in the same press
    fresh(g);
    g.press(good, 1000, 1070);
    g.press({500, 500, 500}, 1300, 1302);
    CHECK(g.actions(1302, 5000) == 0);
  }
  {
    GateRig g;  // noise first, then the button
    fresh(g);
    g.press({500}, 1000, 1001);
    g.press(good, 1300, 1370);
    CHECK(g.actions(1370, 5000) == 0);
  }
  {
    GateRig g;  // damaged or experiment captures never act, but they extend the silence
    fresh(g);
    g.capture.overflow = true;
    CHECK(!g.press(good, 1000, 1070).hasCode);
    g.capture.overflow = false;
    g.capture.captureLoss = true;
    g.press(good, 3000, 3070);
    g.capture.captureLoss = false;
    g.capture.inExperiment = true;
    CHECK(g.press(good, 5000, 5070).hasCode);  // still reported
    g.capture.inExperiment = false;
    g.press(good, 5769, 5839);  // the same hold, after experiment mode ended
    CHECK(g.actions(5839, 9000) == 0);
  }
  {
    GateRig g;  // a loss cancels the press and an undelivered decision
    fresh(g);
    g.press(good, 1000, 1070);
    g.gate.block(1100);
    CHECK(g.actions(1100, 4000) == 0);
    g.press(good, 5000, 5070);
    g.press({500}, 5800, 5801);
    g.gate.block(5801);
    CHECK(g.actions(5801, 9000) == 0);
  }
  {
    GateRig g;  // the store changed between the press and the decision
    fresh(g);
    g.press(good, 1000, 1070);
    g.table.generation = 8;
    CHECK(g.actions(1070, 4000) == 0);
  }
  {
    GateRig g;  // too old to run, and not run later either
    fresh(g);
    g.press(good, 1000, 1070);
    CHECK(g.poll(1770 + DECISION_MAX_AGE_MS + 1) == 0);
    CHECK(g.actions(2800, 5000) == 0);
  }
  {
    GateRig g;  // overlapping times can't be trusted
    fresh(g);
    g.press(good, 1000, 1070);
    g.press(good, 1050, 1120);
    CHECK(g.actions(1120, 5000) == 0);
  }
}

// Edges to decision through the real engine, in the order capture_integration.md gives.
void testEndToEnd() {
  Rig r;
  GateRig g;
  g.useCode();
  g.rules = {{6, 1, true}};
  g.gate.begin(r.now / 1000);
  uint32_t losses = r.engine.lossEvents();
  int fired = 0;
  auto run = [&](uint64_t ms) {
    for (uint64_t i = 0; i < ms; ++i) {
      r.now += 1000;
      r.engine.poll(r.now);
      if (r.engine.lossEvents() != losses) {
        losses = r.engine.lossEvents();
        g.gate.block(r.now / 1000);
      }
      if (const Capture* c = r.engine.front()) {
        g.gate.observe(analyse(*c, g.table));
        r.engine.popFront();
      }
      fired += g.poll(r.now / 1000, r.engine.receiverIdle() && r.engine.queued() == 0) == 6;
    }
  };
  run(1000);
  r.send(nec(NEC_VALUE));
  run(600);
  CHECK(fired == 0);
  run(2000);
  CHECK(fired == 1);

  // NEC sends a marker every 108 ms while held. The first marker joins the first capture.
  r.send(join(nec(NEC_VALUE), 40000, NEC_REPEAT));
  for (int i = 0; i < 10; ++i) {
    r.now += 96000;
    r.send(NEC_REPEAT);
  }
  run(3000);
  CHECK(r.engine.lossEvents() > 0);  // intentionally starved the four-capture FIFO
  CHECK(fired == 1);                 // the entire uncertain press was suppressed

  // The same hold while the loop services its receiver and keeps the queue drained.
  const uint32_t priorLosses = r.engine.lossEvents();
  r.send(join(nec(NEC_VALUE), 40000, NEC_REPEAT));
  for (int i = 0; i < 10; ++i) {
    run(96);
    r.send(NEC_REPEAT);
  }
  run(699);
  CHECK(fired == 1);
  run(1500);
  CHECK(fired == 2 && r.engine.lossEvents() == priorLosses);

  // A missed pulse during the silence cancels the press.
  const int before = fired;
  r.send(nec(NEC_VALUE));
  run(300);
  r.source.missedEdge(false);
  r.source.missedEdge(true);
  run(3000);
  CHECK(fired == before);
  r.send(nec(NEC_VALUE));
  run(3000);
  CHECK(fired == before + 1);
}

}  // namespace

int main(int argc, char** argv) {
  const bool print = argc > 1 && strcmp(argv[1], "--events") == 0;
  testEvents(print);
  if (!print) {
    testCaptureBoundary();
    testGapAroundIdleLimit();
    testPollIsBounded();
    testSequenceAndFences();
    testStartRequirements();
    testOverflow();
    testQueueFull();
    testPopDuringCapture();
    testRingOverflow();
    testMissedEdges();
    testLineStuckLow();
    testUnavailableAndCounterLoss();
    testSequenceExhaustion();
    testDecoding();
    testDecodingRejects();
    testMatcherLimits();
    testGateTiming();
    testGateOverlap();
    testGateRefuses();
    testEndToEnd();
    printf("%d checks, %d failures\n", checks, failures);
  }
  return failures == 0 ? 0 : 1;
}
