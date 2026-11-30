// Host tests: PING/PONG state machine, peer tracking, timeouts, link quality, APC, and
// reliable TEXT (ACK, retries, duplicate suppression), run as two simulated nodes over a
// time-based shared channel (test/common/sim_medium.h). No hardware, no RF.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "../common/sim_medium.h"
#include "link/airtime_budget.h"
#include "link/link_manager.h"
#include "link/receive_pipeline.h"

using namespace drivelink;
using namespace drivelink::link;

namespace {

uint32_t rngState = 1;
uint32_t testRandom() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

constexpr ApcConfig APC{-9, 0, 0, 10.0f, 3.0f, 3, -7.5f, -121.0f, 1};

struct Node {
  uint32_t id;
  sim::Radio radio;
  DutyCycleLimiter duty;
  PowerControl apc;
  PeerTable peers;
  ReceivePipeline pipeline;
  LinkManager link;
  uint32_t lastTextCount = 0;
  uint32_t textsDeliveredToApp = 0;

  Node(sim::Medium& m, uint32_t nodeId, uint16_t dutyPermille = 20)
      : id(nodeId),
        radio(m),
        duty(3600000, dutyPermille),
        apc(APC),
        peers(30000, 300000),
        pipeline(nodeId),
        link(LinkConfig{nodeId, 10000, 1000, 2000, 20, 200, 10}, defaultMacConfig(nodeId), radio, duty, apc,
             peers, &testRandom) {}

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
      if (!t.outgoing) textsDeliveredToApp++;
    }
  }
};

constexpr uint32_t A_ID = 0xC1E2B70C;
constexpr uint32_t B_ID = 0xC1E2B358;

void run(sim::Medium& m, Node& a, Node& b, uint32_t& now, uint32_t durationMs) {
  const uint32_t end = now + durationMs;
  for (; now < end; ++now) {
    m.step(now);
    a.step(now);
    b.step(now);
  }
}

struct Pair {
  sim::Medium m;
  Node a;
  Node b;
  uint32_t now = 1000;
  Pair(uint16_t dutyA = 20, sim::Params p = sim::Params()) : m(p), a(m, A_ID, dutyA), b(m, B_ID) {
    a.link.begin(now);
    b.link.begin(now);
  }
  void run(uint32_t ms) { ::run(m, a, b, now, ms); }
};

}  // namespace

void setUp() { rngState = 1; }
void tearDown() {}

void test_two_nodes_discover_and_measure_each_other() {
  Pair n;
  n.run(60000);

  TEST_ASSERT_EQUAL(LinkState::Connected, n.a.peers.overall(n.now));
  TEST_ASSERT_EQUAL(LinkState::Connected, n.b.peers.overall(n.now));
  const PeerInfo* pb = n.a.peers.find(B_ID);
  TEST_ASSERT_NOT_NULL(pb);
  TEST_ASSERT_TRUE(n.a.link.stats().pongsReceived >= 4);
  TEST_ASSERT_TRUE(pb->rtt.valid);
  // RTT = PING air (52) + reply delay (20..200) + PONG backoff (0..56) + CAD (5) + PONG air (72)
  // + start delays.
  TEST_ASSERT_TRUE(pb->rtt.minMs >= 140 && pb->rtt.maxMs <= 420);
  TEST_ASSERT_TRUE(pb->inbound.valid);
  TEST_ASSERT_TRUE(pb->outbound.valid);
  TEST_ASSERT_EQUAL_UINT8(100, pb->pdrPercent());
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().pongTimeouts);
}

void test_tx_gate_disabled_sends_nothing_and_counts_nothing_as_lost() {
  Pair n;
  n.a.radio.txEnabled = false;
  n.b.radio.txEnabled = false;
  const uint16_t seqBefore = n.a.link.nextSeq();
  n.run(60000);

  TEST_ASSERT_EQUAL_UINT32(0, n.a.radio.framesSent + n.b.radio.framesSent);
  TEST_ASSERT_TRUE(n.a.link.macStats().txBlockedByGate >= 5);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().pingsSent);
  TEST_ASSERT_TRUE(n.a.link.stats().pingsDropped >= 5);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().pongTimeouts);
  TEST_ASSERT_EQUAL_UINT16(seqBefore, n.a.link.nextSeq());  // blocked sends consume no seq
  TEST_ASSERT_EQUAL(LinkState::NoPeers, n.a.peers.overall(n.now));
  TEST_ASSERT_EQUAL_UINT64(0, n.a.duty.usedUs(n.now));
}

void test_apc_lowers_power_on_strong_link_and_never_exceeds_ceiling() {
  Pair n;
  n.run(120000);
  // Bench distance: SNR saturates, margin stays ~17.5 dB -> power walks down to the minimum.
  TEST_ASSERT_EQUAL_INT8(-9, n.a.apc.currentDbm());
  TEST_ASSERT_EQUAL_INT8(-9, n.b.apc.currentDbm());
  TEST_ASSERT_TRUE(n.a.radio.maxPowerSeen <= 0);
  TEST_ASSERT_TRUE(n.b.radio.maxPowerSeen <= 0);
}

void test_apc_holds_ceiling_on_weak_link() {
  Pair n;
  n.a.radio.pathLossDb = 115.0f;  // at 0 dBm: RSSI -115, margin 6 dB < target - hysteresis
  n.b.radio.pathLossDb = 115.0f;
  n.run(120000);
  TEST_ASSERT_EQUAL_INT8(0, n.a.apc.currentDbm());
  TEST_ASSERT_TRUE(n.a.radio.maxPowerSeen <= 0);
  TEST_ASSERT_EQUAL(LinkState::Connected, n.a.peers.overall(n.now));
}

void test_lost_replies_reduce_pdr_step_up_power_then_link_lost() {
  Pair n;
  n.run(120000);
  TEST_ASSERT_EQUAL_INT8(-9, n.a.apc.currentDbm());

  n.b.radio.dropOutgoing = true;  // everything B sends is lost from now on
  n.run(25000);
  const PeerInfo* pb = n.a.peers.find(B_ID);
  TEST_ASSERT_NOT_NULL(pb);
  TEST_ASSERT_TRUE(n.a.link.stats().pongTimeouts >= 1);
  TEST_ASSERT_TRUE(pb->pdrPercent() < 100);
  TEST_ASSERT_TRUE(n.a.apc.currentDbm() > -9);  // stepped up on loss

  n.run(20000);  // > 30 s link timeout since B was last heard
  TEST_ASSERT_EQUAL(LinkState::Lost, n.a.peers.overall(n.now));
  TEST_ASSERT_TRUE(n.a.link.stats().linkLostEvents >= 1);
  TEST_ASSERT_EQUAL_INT8(0, n.a.apc.currentDbm());  // re-acquire at the ceiling

  n.b.radio.dropOutgoing = false;  // link comes back
  n.run(30000);
  TEST_ASSERT_EQUAL(LinkState::Connected, n.a.peers.overall(n.now));
}

void test_duty_cycle_limiter_blocks_transmissions() {
  Pair n(0);  // A has a zero duty-cycle budget
  n.run(60000);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.radio.framesSent);
  TEST_ASSERT_TRUE(n.a.link.macStats().dutyDeferrals >= 5);
  TEST_ASSERT_TRUE(n.a.link.stats().pingsDropped >= 4);  // deferred until stale, then dropped
}

void test_one_hour_duty_cycle_matches_budget() {
  Pair n;
  n.run(3600000);
  const uint32_t ppm = n.a.duty.usedPpm(n.now);
  char msg[96];
  snprintf(msg, sizeof(msg), "1 h simulated duty cycle: A %lu ppm, B %lu ppm, sim losses %lu",
           static_cast<unsigned long>(ppm), static_cast<unsigned long>(n.b.duty.usedPpm(n.now)),
           static_cast<unsigned long>(n.m.truth.lost()));
  TEST_MESSAGE(msg);
  // Nominal 123.392 ms per 10 s = 12339 ppm (1.23%); jitter averages out.
  TEST_ASSERT_TRUE_MESSAGE(ppm > 11500 && ppm < 13300, "duty cycle outside expected band");
  TEST_ASSERT_TRUE(ppm < 20000);  // enforced limit 2.0%
}

void test_late_and_overheard_pongs_do_not_count() {
  Pair n;
  n.b.radio.txEnabled = false;  // B silent: A's pings go unanswered
  n.run(12000);                 // A has sent at least one PING
  TEST_ASSERT_TRUE(n.a.link.stats().pingsSent >= 1);

  protocol::Packet ping;
  TEST_ASSERT_EQUAL(protocol::DecodeResult::Ok,
                    protocol::decode(n.a.radio.lastSent, n.a.radio.lastSentLen, ping));
  n.run(3000);  // past the 2 s pong timeout: cycle closed

  auto injectPong = [&](uint32_t answersId, uint16_t seq) {
    protocol::Packet pong;
    pong.header.type = protocol::MessageType::Pong;
    pong.header.senderId = B_ID;
    pong.header.seq = static_cast<uint16_t>(500 + seq);
    pong.header.timestampMs = n.now;
    protocol::PongPayload pp;
    pp.pingSenderId = answersId;
    pp.pingSeq = ping.header.seq;
    pp.pingTimestampMs = ping.header.timestampMs;
    protocol::writePongPayload(pp, pong);
    uint8_t buf[protocol::MAX_PACKET_SIZE];
    const size_t len = protocol::encode(pong, buf, sizeof(buf));
    n.a.radio.deliver(buf, len, -60.0f);
  };
  injectPong(A_ID, 1);        // answers our ping, but too late
  injectPong(0x12345678, 2);  // answers someone else
  n.run(100);

  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().pongsLate);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().pongsOverheard);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().pongsReceived);
}

void test_ping_schedule_respects_interval_and_jitter() {
  Pair n;
  uint32_t lastPingAt = 0;
  uint32_t lastCount = 0;
  // The interval is scheduled when the PING is queued; on air it may move by the MAC
  // backoff (0..56 ms), a channel check (5 ms) and, rarely, a busy-channel retry.
  constexpr uint32_t MAC_SLACK_MS = 150;
  for (uint32_t end = n.now + 300000; n.now < end; ++n.now) {
    n.m.step(n.now);
    n.a.step(n.now);
    n.b.step(n.now);
    if (n.a.link.stats().pingsSent != lastCount) {
      if (lastCount > 0) {
        const uint32_t gap = n.now - lastPingAt;
        TEST_ASSERT_TRUE(gap >= 9000 - MAC_SLACK_MS && gap <= 11000 + MAC_SLACK_MS);
      }
      lastCount = n.a.link.stats().pingsSent;
      lastPingAt = n.now;
    }
  }
  TEST_ASSERT_TRUE(lastCount >= 27);
}

// ---- Reliable TEXT ------------------------------------------------------------------

void test_text_is_acked_on_a_clean_channel() {
  Pair n;
  n.run(15000);
  TEST_ASSERT_EQUAL(SubmitResult::Queued, n.a.link.sendText("hello", 5, n.now));
  n.run(2000);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().textsSent);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().textsDelivered);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.macStats().retransmissions);
  TEST_ASSERT_EQUAL_UINT32(1, n.b.link.stats().textsReceived);
  TEST_ASSERT_EQUAL_UINT32(1, n.b.link.stats().acksSent);
  TEST_ASSERT_EQUAL_STRING("hello", n.b.link.lastText().text);

  TxEvent ev;
  bool delivered = false;
  while (n.a.link.popEvent(ev)) {
    if (ev.kind == TxEvent::Kind::Delivered) {
      delivered = true;
      TEST_ASSERT_EQUAL(protocol::MessageType::Text, ev.type);
      TEST_ASSERT_EQUAL_UINT8(1, ev.attempts);
      TEST_ASSERT_EQUAL_STRING("hello", ev.text);
      // TEXT air (~51 ms) + turnaround + ACK backoff/CAD + ACK air (62 ms) + tails
      TEST_ASSERT_TRUE(ev.sinceFirstTxMs > 110 && ev.sinceFirstTxMs < 220);
    }
  }
  TEST_ASSERT_TRUE(delivered);
}

void test_lost_ack_causes_retry_and_duplicate_is_suppressed() {
  Pair n;
  n.run(15000);
  n.b.radio.dropNextOutgoing = 1;  // B's first ACK is lost
  n.a.link.sendText("once", 4, n.now);
  n.run(3000);

  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().textsDelivered);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().textsFailed);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.macStats().retransmissions);
  TEST_ASSERT_EQUAL_UINT32(1, n.b.link.stats().textsReceived);         // delivered once
  TEST_ASSERT_EQUAL_UINT32(1, n.b.textsDeliveredToApp);
  TEST_ASSERT_EQUAL_UINT32(1, n.b.link.stats().duplicatesSuppressed);  // the retry
  TEST_ASSERT_EQUAL_UINT32(2, n.b.link.stats().acksSent);              // re-ACKed
  TEST_ASSERT_EQUAL_UINT32(1, n.b.pipeline.stats().duplicates);
}

void test_retries_are_bounded_and_identical() {
  Pair n;
  n.run(15000);
  n.b.radio.txEnabled = false;  // B hears everything but can never ACK
  const uint16_t seq = n.a.link.nextSeq();
  const uint32_t framesBefore = n.a.radio.framesSent;
  n.a.link.sendText("nobody acks", 11, n.now);

  uint8_t first[protocol::MAX_PACKET_SIZE] = {};
  size_t firstLen = 0;
  uint32_t identicalCopies = 0;
  uint32_t seen = n.a.radio.framesSent;
  for (uint32_t end = n.now + 10000; n.now < end; ++n.now) {
    n.m.step(n.now);
    n.a.step(n.now);
    n.b.step(n.now);
    if (n.a.radio.framesSent != seen) {
      seen = n.a.radio.framesSent;
      protocol::Packet p;
      if (protocol::decode(n.a.radio.lastSent, n.a.radio.lastSentLen, p) != protocol::DecodeResult::Ok ||
          p.header.type != protocol::MessageType::Text) {
        continue;
      }
      if (firstLen == 0) {
        memcpy(first, n.a.radio.lastSent, n.a.radio.lastSentLen);
        firstLen = n.a.radio.lastSentLen;
        TEST_ASSERT_EQUAL_UINT16(seq, p.header.seq);
      } else {
        TEST_ASSERT_EQUAL_UINT32(firstLen, n.a.radio.lastSentLen);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(first, n.a.radio.lastSent, firstLen);
      }
      identicalCopies++;
    }
  }
  (void)framesBefore;
  TEST_ASSERT_EQUAL_UINT32(1 + link_config::TEXT_MAX_RETRIES, identicalCopies);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.stats().textsFailed);
  TEST_ASSERT_EQUAL_UINT32(1, n.a.link.macStats().retriesExhausted);
  TEST_ASSERT_EQUAL_UINT32(1, n.b.link.stats().textsReceived);
  TEST_ASSERT_EQUAL_UINT32(link_config::TEXT_MAX_RETRIES, n.b.link.stats().duplicatesSuppressed);
}

void test_simultaneous_texts_from_both_nodes_all_delivered_once() {
  Pair n;
  n.run(15000);
  n.m.trace = getenv("SIM_TRACE") != nullptr;
  char text[16];
  constexpr int ROUNDS = 40;
  for (int i = 0; i < ROUNDS; ++i) {
    // Both nodes submit at exactly the same millisecond: the worst case for CSMA.
    snprintf(text, sizeof(text), "A%02d", i);
    n.a.link.sendText(text, strlen(text), n.now);
    snprintf(text, sizeof(text), "B%02d", i);
    n.b.link.sendText(text, strlen(text), n.now);
    n.run(1500);
  }
  n.run(5000);
  char msg[160];
  snprintf(msg, sizeof(msg),
           "simultaneous x%d: A delivered %lu retries %lu | B delivered %lu retries %lu | lost on air %lu",
           ROUNDS, static_cast<unsigned long>(n.a.link.stats().textsDelivered),
           static_cast<unsigned long>(n.a.link.macStats().retransmissions),
           static_cast<unsigned long>(n.b.link.stats().textsDelivered),
           static_cast<unsigned long>(n.b.link.macStats().retransmissions),
           static_cast<unsigned long>(n.m.truth.lost()));
  TEST_MESSAGE(msg);
  TEST_ASSERT_EQUAL_UINT32(ROUNDS, n.a.link.stats().textsDelivered);
  TEST_ASSERT_EQUAL_UINT32(ROUNDS, n.b.link.stats().textsDelivered);
  TEST_ASSERT_EQUAL_UINT32(ROUNDS, n.a.textsDeliveredToApp);  // each once, no duplicates
  TEST_ASSERT_EQUAL_UINT32(ROUNDS, n.b.textsDeliveredToApp);
}

void test_text_never_delays_a_pong_beyond_one_frame() {
  // PONGs (HEARTBEAT) outrank TEXT; a burst of TEXT must not cost any ping cycle.
  Pair n;
  n.run(15000);
  const uint32_t timeoutsBefore = n.a.link.stats().pongTimeouts + n.b.link.stats().pongTimeouts;
  char text[8];
  const uint32_t lostBefore = n.m.truth.lost();
  // Worst PONG queueing delay: reply delay (200) + waiting for our own TEXT's ACK (160)
  // + one TEXT frame already started (backoff 56 + CAD 5 + air ~46 + tail 7) + its backoff/CAD.
  constexpr uint32_t PONG_AGE_BOUND_MS = 200 + 160 + 56 + 5 + 46 + 7 + 56 + 5 + 20;
  uint32_t worstPongAge = 0;
  uint32_t pongs = 0;
  for (int i = 0; i < 60; ++i) {
    snprintf(text, sizeof(text), "%d", i);
    n.a.link.sendText(text, strlen(text), n.now);
    for (int k = 0; k < 500; ++k) {
      n.run(1);
      TxEvent ev;
      for (Node* x : {&n.a, &n.b}) {
        while (x->link.popEvent(ev)) {
          if (ev.kind != TxEvent::Kind::Transmitted || ev.type != protocol::MessageType::Pong) continue;
          pongs++;
          if (ev.ageMs > worstPongAge) worstPongAge = ev.ageMs;
        }
      }
    }
  }
  const uint32_t lostOnAir = n.m.truth.lost() - lostBefore;
  const uint32_t newTimeouts = n.a.link.stats().pongTimeouts + n.b.link.stats().pongTimeouts - timeoutsBefore;
  char msg[160];
  snprintf(msg, sizeof(msg), "TEXT burst: %lu PONGs, worst PONG age %lu ms (bound %lu), frames lost on air %lu, "
           "pong timeouts %lu", static_cast<unsigned long>(pongs), static_cast<unsigned long>(worstPongAge),
           static_cast<unsigned long>(PONG_AGE_BOUND_MS), static_cast<unsigned long>(lostOnAir),
           static_cast<unsigned long>(newTimeouts));
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE(pongs >= 5);
  TEST_ASSERT_TRUE(worstPongAge <= PONG_AGE_BOUND_MS);
  TEST_ASSERT_EQUAL_UINT32(0, n.a.link.stats().pongsDropped + n.b.link.stats().pongsDropped);
  // CSMA is not collision-free: a ping cycle may be lost, but only to a real loss on air.
  TEST_ASSERT_TRUE(newTimeouts <= lostOnAir);
  TEST_ASSERT_EQUAL_UINT32(60, n.a.link.stats().textsDelivered);  // ARQ recovered every TEXT
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_two_nodes_discover_and_measure_each_other);
  RUN_TEST(test_tx_gate_disabled_sends_nothing_and_counts_nothing_as_lost);
  RUN_TEST(test_apc_lowers_power_on_strong_link_and_never_exceeds_ceiling);
  RUN_TEST(test_apc_holds_ceiling_on_weak_link);
  RUN_TEST(test_lost_replies_reduce_pdr_step_up_power_then_link_lost);
  RUN_TEST(test_duty_cycle_limiter_blocks_transmissions);
  RUN_TEST(test_one_hour_duty_cycle_matches_budget);
  RUN_TEST(test_late_and_overheard_pongs_do_not_count);
  RUN_TEST(test_ping_schedule_respects_interval_and_jitter);
  RUN_TEST(test_text_is_acked_on_a_clean_channel);
  RUN_TEST(test_lost_ack_causes_retry_and_duplicate_is_suppressed);
  RUN_TEST(test_retries_are_bounded_and_identical);
  RUN_TEST(test_simultaneous_texts_from_both_nodes_all_delivered_once);
  RUN_TEST(test_text_never_delays_a_pong_beyond_one_frame);
  return UNITY_END();
}
