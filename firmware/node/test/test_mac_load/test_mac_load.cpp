// Simulation load sweep: two nodes, bidirectional TEXT traffic at increasing load, comparing
//   P1.5  no channel check, no backoff, no ACK (fire and forget: the old behaviour)
//   P1.6  CAD listen-before-talk + random backoff + ACK/retry + duplicate suppression
//   P1.6+ same, assuming the CAD->RX handover always receives the detected frame
// on the time-based medium of test/common/sim_medium.h, with bench-measured radio timings.
// PING/PONG runs underneath, as on the boards.
//
// "Channel-limited" runs disable the duty-cycle limiter to show what the MAC itself does at
// loads far above anything the 2.0% duty cycle allows (the "duty" column says how far above).
// Those are NOT permitted operating points; one run at the real 2.0% limit shows throttling.
//
// The table is printed with `pio test -e native -f test_mac_load -v`.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include <unity.h>

#include "../common/sim_medium.h"
#include "link/link_manager.h"
#include "link/receive_pipeline.h"

using namespace drivelink;
using namespace drivelink::link;

namespace {

uint32_t macRng = 1;
uint32_t macRandom() {
  macRng = macRng * 1664525u + 1013904223u;
  return macRng >> 8;
}

struct Lcg {
  uint32_t s;
  uint32_t next() {
    s = s * 1103515245u + 12345u;
    return s >> 8;
  }
  double uniform() { return (next() & 0xFFFFFF) / 16777216.0; }
};

constexpr ApcConfig APC{-9, 0, 0, 10.0f, 3.0f, 3, -7.5f, -121.0f, 1};

enum class Variant { P15, P16, P16Handover };
const char* variantName(Variant v) {
  return v == Variant::P15 ? "P1.5" : v == Variant::P16 ? "P1.6" : "P1.6+";
}

struct Node {
  char role;
  uint32_t id;
  sim::Radio radio;
  DutyCycleLimiter duty;
  PowerControl apc;
  PeerTable peers;
  ReceivePipeline pipeline;
  LinkManager link;
  uint32_t lastTextCount = 0;
  std::map<std::string, int> received;  // text -> times delivered to the app
  std::map<std::string, uint32_t> receivedAt;

  Node(sim::Medium& m, char r, uint32_t nodeId, uint16_t dutyPermille, const MacConfig& mac)
      : role(r),
        id(nodeId),
        radio(m),
        duty(3600000, dutyPermille),
        apc(APC),
        peers(30000, 300000),
        pipeline(nodeId),
        link(LinkConfig{nodeId, 10000, 1000, 2000, 20, 200, link_config::ACK_TURNAROUND_MS}, mac, radio, duty,
             apc, peers, &macRandom) {}

  void step(uint32_t now) {
    transport::RxFrame f;
    while (radio.receive(f)) {
      protocol::Packet p;
      const RxResult r = pipeline.process(f.data, f.length, now, p);
      if (r.outcome == RxOutcome::Accepted) {
        link.onPacket(p, f.quality, now);
      } else if (r.outcome == RxOutcome::Rejected && r.seqVerdict == SeqVerdict::Duplicate) {
        link.onDuplicate(p, f.quality, now);
      }
    }
    link.tick(now);
    const TextEvent& t = link.lastText();
    if (t.count != lastTextCount) {
      lastTextCount = t.count;
      if (!t.outgoing) {
        if (received[t.text]++ == 0) receivedAt[t.text] = now;
      }
    }
  }
};

struct Result {
  uint32_t offered = 0, delivered = 0, dupDelivered = 0, failed = 0, retries = 0, dupSuppressed = 0;
  uint32_t frames = 0, lostSimultaneous = 0, lostOther = 0, dutyDeferrals = 0;
  double airA = 0, airB = 0;
  std::vector<uint32_t> lat;
  uint32_t pongTimeouts = 0, pingCycles = 0;
};

uint32_t pctl(std::vector<uint32_t> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  size_t k = static_cast<size_t>(p / 100.0 * v.size() + 0.5);
  if (k > 0) k--;
  if (k >= v.size()) k = v.size() - 1;
  return v[k];
}

// pattern: gapMs > 0 -> both nodes submit at the same ms every gapMs ("simultaneous");
//          gapMs == 0 -> independent Poisson arrivals at `ratePerNode` msgs/s per node.
Result runLoad(Variant v, uint32_t gapMs, double ratePerNode, uint32_t durationMs, uint16_t dutyPermille,
               uint32_t seed) {
  macRng = seed;
  sim::Params p;
  p.cadEnabled = v != Variant::P15;
  p.cadGotoRx = v == Variant::P16Handover;
  sim::Medium m(p);
  MacConfig macA = defaultMacConfig(0xC1E2B70C), macB = defaultMacConfig(0xC1E2B358);
  if (v == Variant::P15) {  // send at once: no random backoff
    macA.cwMinSlots = macA.cwMaxSlots = macA.cwControlSlots = 1;
    macB.cwMinSlots = macB.cwMaxSlots = macB.cwControlSlots = 1;
  }
  Node a(m, 'A', 0xC1E2B70C, dutyPermille, macA), b(m, 'B', 0xC1E2B358, dutyPermille, macB);
  Node* nodes[2] = {&a, &b};
  uint32_t now = 1000;
  a.link.begin(now);
  b.link.begin(now);
  for (uint32_t end = now + 20000; now < end; ++now) {  // link up, APC settled
    m.step(now);
    a.step(now);
    b.step(now);
  }
  const uint32_t lossBefore = m.truth.lostSimultaneous + m.truth.lostOverlap;
  const uint32_t otherBefore = m.truth.lostDeaf;
  const uint32_t framesBefore = m.truth.framesOnAir;
  const uint32_t pongTimeoutsBefore = a.link.stats().pongTimeouts + b.link.stats().pongTimeouts;
  const uint32_t cyclesBefore = a.link.stats().pingCycles + b.link.stats().pingCycles;
  const uint32_t airBeforeA = static_cast<uint32_t>(a.link.macStats().airtimeChargedUs / 1000);
  const uint32_t airBeforeB = static_cast<uint32_t>(b.link.macStats().airtimeChargedUs / 1000);

  Lcg gen{seed * 7919u + 1};
  std::map<std::string, uint32_t> submittedAt;
  uint32_t counter[2] = {0, 0};
  uint32_t nextAt[2] = {now, now};
  auto expo = [&](double rate) { return static_cast<uint32_t>(-log(1.0 - gen.uniform()) * 1000.0 / rate); };
  if (gapMs == 0) {
    nextAt[0] = now + expo(ratePerNode);
    nextAt[1] = now + expo(ratePerNode);
  }
  const uint32_t trafficEnd = now + durationMs;
  char text[16];
  Result r;
  for (; now < trafficEnd + 15000; ++now) {
    m.step(now);
    if (now < trafficEnd) {
      for (int i = 0; i < 2; ++i) {
        if (now != nextAt[i]) continue;
        snprintf(text, sizeof(text), "%c%05lu-abcde", nodes[i]->role, static_cast<unsigned long>(counter[i]++));
        nodes[i]->link.sendText(text, strlen(text), now, v != Variant::P15);
        submittedAt[text] = now;
        r.offered++;
        nextAt[i] = gapMs > 0 ? now + gapMs : now + 1 + expo(ratePerNode);
      }
    }
    a.step(now);
    b.step(now);
  }
  for (int i = 0; i < 2; ++i) {
    Node& rx = *nodes[1 - i];
    for (const auto& kv : rx.received) {
      r.delivered++;
      r.dupDelivered += kv.second - 1;
      r.lat.push_back(rx.receivedAt[kv.first] - submittedAt[kv.first]);
    }
    r.failed += nodes[i]->link.stats().textsFailed;
    r.retries += nodes[i]->link.macStats().retransmissions;
    r.dupSuppressed += nodes[i]->link.stats().duplicatesSuppressed;
    r.dutyDeferrals += nodes[i]->link.macStats().dutyDeferrals;
  }
  r.frames = m.truth.framesOnAir - framesBefore;
  r.lostSimultaneous = m.truth.lostSimultaneous + m.truth.lostOverlap - lossBefore;
  r.lostOther = m.truth.lostDeaf - otherBefore;
  r.airA = static_cast<double>(a.link.macStats().airtimeChargedUs / 1000 - airBeforeA);
  r.airB = static_cast<double>(b.link.macStats().airtimeChargedUs / 1000 - airBeforeB);
  r.pongTimeouts = a.link.stats().pongTimeouts + b.link.stats().pongTimeouts - pongTimeoutsBefore;
  r.pingCycles = a.link.stats().pingCycles + b.link.stats().pingCycles - cyclesBefore;
  return r;
}

void printRow(const char* load, Variant v, const Result& r, uint32_t durationMs) {
  const double dutyPct = 100.0 * (r.airA > r.airB ? r.airA : r.airB) / (durationMs + 15000.0);
  printf("| %-14s | %-5s | %5lu | %5lu | %6.2f%% | %3lu | %4lu | %4lu | %4lu | %5lu / %5lu / %5lu | %5lu | %4lu | %4lu | %5.1f%% | %lu/%lu |\n",
         load, variantName(v), static_cast<unsigned long>(r.offered), static_cast<unsigned long>(r.delivered),
         r.offered ? 100.0 * r.delivered / r.offered : 0.0, static_cast<unsigned long>(r.dupDelivered),
         static_cast<unsigned long>(r.failed), static_cast<unsigned long>(r.retries),
         static_cast<unsigned long>(r.dupSuppressed), static_cast<unsigned long>(pctl(r.lat, 50)),
         static_cast<unsigned long>(pctl(r.lat, 95)), static_cast<unsigned long>(pctl(r.lat, 100)),
         static_cast<unsigned long>(r.frames), static_cast<unsigned long>(r.lostSimultaneous),
         static_cast<unsigned long>(r.lostOther), dutyPct, static_cast<unsigned long>(r.pongTimeouts),
         static_cast<unsigned long>(r.pingCycles));
}

void header(const char* title) {
  printf("\n%s\n", title);
  printf("| Load           | MAC   | Sent  | Dlvd  | PDR     | Dup | Fail | Retx | DupS | Latency p50 / p95 / max ms | Frames | Coll | Othr | Duty   | PONG to/cycles |\n");
  printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
}

constexpr uint32_t SIM_MS = 300000;

}  // namespace

void setUp() {}
void tearDown() {}

void test_simultaneous_load_sweep() {
  header("Simultaneous pairs (both nodes submit in the same ms), 300 s each, channel-limited (duty limiter off):");
  const uint32_t gaps[] = {4000, 2000, 1000, 500, 250};
  for (uint32_t gap : gaps) {
    char load[24];
    snprintf(load, sizeof(load), "pair every %lums", static_cast<unsigned long>(gap));
    Result res[3];
    for (int vi = 0; vi < 3; ++vi) {
      res[vi] = runLoad(static_cast<Variant>(vi), gap, 0, SIM_MS, 1000, 42);
      printRow(load, static_cast<Variant>(vi), res[vi], SIM_MS);
    }
    // Reliable delivery, exactly once, wherever the channel has capacity left.
    TEST_ASSERT_EQUAL_UINT32(0, res[1].dupDelivered);
    TEST_ASSERT_EQUAL_UINT32(0, res[2].dupDelivered);
    if (gap >= 1000) {
      TEST_ASSERT_EQUAL_UINT32(res[1].offered, res[1].delivered);
      TEST_ASSERT_TRUE(res[1].delivered > res[0].delivered);  // better than fire-and-forget
    }
  }
}

void test_poisson_load_sweep() {
  header("Independent Poisson arrivals per node, 300 s each, channel-limited (duty limiter off):");
  const double rates[] = {0.05, 0.1, 0.2, 0.5, 1.0, 2.0};
  for (double rate : rates) {
    char load[24];
    snprintf(load, sizeof(load), "%.2f msg/s/node", rate);
    Result res[2];
    for (int vi = 0; vi < 2; ++vi) {
      res[vi] = runLoad(static_cast<Variant>(vi), 0, rate, SIM_MS, 1000, 7);
      printRow(load, static_cast<Variant>(vi), res[vi], SIM_MS);
    }
    TEST_ASSERT_EQUAL_UINT32(0, res[1].dupDelivered);
    if (rate <= 1.0) TEST_ASSERT_EQUAL_UINT32(res[1].offered, res[1].delivered);
  }
}

void test_regulatory_duty_limit_throttles_instead_of_exceeding() {
  // 0.5 msg/s per node needs ~7% duty: the 2.0% limiter must hold the line. Run long enough
  // for the 1 h budget (72 s of airtime) to run out.
  header("At the real 2.0% duty-cycle limit, 0.5 msg/s per node for 15 min (needs ~7%):");
  const Result r = runLoad(Variant::P16, 0, 0.5, 900000, 20, 9);
  printRow("0.50 msg/s/node", Variant::P16, r, 900000);
  printf("duty deferrals %lu: messages beyond the budget wait, then expire (TEXT TTL 10 s)\n",
         static_cast<unsigned long>(r.dutyDeferrals));
  TEST_ASSERT_TRUE(r.dutyDeferrals > 0);
  TEST_ASSERT_TRUE(r.failed > 0);
  TEST_ASSERT_TRUE(r.airA <= 72000.0 + 200.0 && r.airB <= 72000.0 + 200.0);  // 2.0% of 1 h, charged
  TEST_ASSERT_EQUAL_UINT32(0, r.dupDelivered);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_simultaneous_load_sweep);
  RUN_TEST(test_poisson_load_sweep);
  RUN_TEST(test_regulatory_duty_limit_throttles_instead_of_exceeding);
  return UNITY_END();
}
