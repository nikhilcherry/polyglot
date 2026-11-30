// Host tests: MAC state machine with a scripted transport. Covers random backoff, busy
// channel handling, priority/hold rules, duty-cycle deferral, expiry, ARQ (retries, ACK
// matching, identical retransmissions) and sequence-number consumption.
#include <deque>
#include <string.h>
#include <vector>
#include <unity.h>

#include "link/mac.h"
#include "transport/lora_airtime.h"
#include "transport/lora_modulation.h"

using namespace drivelink;
using namespace drivelink::link;

namespace {

uint32_t rngState = 1;
uint32_t testRandom() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

// Channel checks finish on the next poll with a scripted result (Free by default);
// a transmission finishes `txMs` after it started.
class ScriptTransport : public transport::Transport {
 public:
  std::deque<transport::ChannelState> script;  // results for the next channel checks
  bool txEnabled = true;
  bool failNextStart = false;
  uint32_t now = 0;
  uint32_t txMs = 60;
  uint32_t checks = 0;
  uint32_t checkTimes[64] = {};
  struct Sent {
    uint32_t atMs;
    std::vector<uint8_t> bytes;
  };
  std::vector<Sent> sent;

  transport::Status begin() override { return transport::Status::Ok; }
  const char* name() const override { return "script"; }
  size_t maxFrameSize() const override { return transport::MAX_FRAME_SIZE; }
  uint32_t airtimeUs(size_t n) const override {
    return transport::loraAirtimeUs(transport::CONFIGURED_MODULATION, n);
  }
  transport::Status startChannelCheck() override {
    if (checks < 64) checkTimes[checks] = now;
    checks++;
    checking_ = true;
    return transport::Status::Ok;
  }
  transport::ChannelState pollChannelCheck() override {
    if (!checking_) return transport::ChannelState::Error;
    checking_ = false;
    if (script.empty()) return transport::ChannelState::Free;
    const transport::ChannelState s = script.front();
    script.pop_front();
    return s;
  }
  transport::Status startSend(const uint8_t* data, size_t length) override {
    if (!txEnabled) return transport::Status::TxDisabled;
    if (failNextStart) {
      failNextStart = false;
      return transport::Status::HardwareError;
    }
    sent.push_back(Sent{now, std::vector<uint8_t>(data, data + length)});
    txEndMs_ = now + txMs;
    sending_ = true;
    return transport::Status::Ok;
  }
  transport::TxProgress pollSend() override {
    if (!sending_) return transport::TxProgress::Idle;
    if (static_cast<int32_t>(now - txEndMs_) < 0) return transport::TxProgress::InProgress;
    sending_ = false;
    return transport::TxProgress::Done;
  }
  bool receive(transport::RxFrame&) override { return false; }

 private:
  bool checking_ = false;
  bool sending_ = false;
  uint32_t txEndMs_ = 0;
};

struct Recorder : MacListener {
  struct Ev {
    char kind;  // 'T' transmitted, 'D' delivered, 'X' dropped
    protocol::MessageType type;
    TxClass cls;
    DropReason reason;
    uint8_t attempts;
    uint32_t atMs;
    uint32_t ageMs;
  };
  std::vector<Ev> evs;
  void onTransmitted(const TxEntry& e, uint32_t now) override { add('T', e, DropReason::Expired, now); }
  void onDelivered(const TxEntry& e, uint32_t now) override { add('D', e, DropReason::Expired, now); }
  void onDropped(const TxEntry& e, DropReason r, uint32_t now) override { add('X', e, r, now); }
  void add(char k, const TxEntry& e, DropReason r, uint32_t now) {
    evs.push_back(Ev{k, e.packet.header.type, e.cls, r, e.attempts, now, now - e.enqueuedAtMs});
  }
  size_t count(char k) const {
    size_t n = 0;
    for (const Ev& e : evs) n += e.kind == k;
    return n;
  }
};

constexpr ApcConfig APC{-9, 0, 0, 10.0f, 3.0f, 3, -7.5f, -121.0f, 1};
constexpr uint32_t NODE = 0xA0A0A0A0;

struct Rig {
  ScriptTransport radio;
  DutyCycleLimiter duty;
  PowerControl apc;
  Recorder rec;
  Mac mac;
  uint32_t now = 1000;

  explicit Rig(uint16_t dutyPermille = 1000)
      : duty(3600000, dutyPermille), apc(APC), mac(defaultMacConfig(NODE), radio, duty, apc, &testRandom, rec) {
    mac.begin(100);
    radio.now = now;
  }
  void run(uint32_t ms) {
    for (uint32_t end = now + ms; now < end; ++now) {
      radio.now = now;
      mac.tick(now);
    }
  }
  protocol::Packet packet(protocol::MessageType type, bool reliable = false, uint8_t len = 4) {
    protocol::Packet p;
    p.header.type = type;
    p.header.flags = reliable ? protocol::FLAG_ACK_REQUESTED : 0;
    p.payloadLength = len;
    for (uint8_t i = 0; i < len; ++i) p.payload[i] = static_cast<uint8_t>('a' + i);
    if (type == protocol::MessageType::Ping) p.payloadLength = 0;
    return p;
  }
  protocol::MessageType sentType(size_t i) const { return static_cast<protocol::MessageType>(radio.sent[i].bytes[3]); }
  uint16_t sentSeq(size_t i) const {
    return static_cast<uint16_t>((radio.sent[i].bytes[9] << 8) | radio.sent[i].bytes[10]);
  }
};

constexpr uint32_t SLOT = link_config::MAC_SLOT_MS;

}  // namespace

void setUp() { rngState = 1; }
void tearDown() {}

void test_initial_backoff_is_random_within_contention_window() {
  uint32_t histogram[link_config::MAC_CW_MIN_SLOTS] = {};
  for (int trial = 0; trial < 400; ++trial) {
    Rig r;
    r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text), r.now);
    const uint32_t t0 = r.now;
    r.run(200);
    TEST_ASSERT_EQUAL_UINT32(1, r.radio.checks);
    const uint32_t wait = r.radio.checkTimes[0] - t0;
    TEST_ASSERT_EQUAL_UINT32(0, wait % SLOT);
    TEST_ASSERT_TRUE(wait / SLOT < link_config::MAC_CW_MIN_SLOTS);
    histogram[wait / SLOT]++;
    TEST_ASSERT_EQUAL_UINT32(r.radio.checkTimes[0], r.radio.sent[0].atMs);  // free -> TX at once
  }
  for (uint32_t h : histogram) TEST_ASSERT_TRUE(h > 20);  // every slot gets used (400/8 = 50 each)
}

void test_busy_channel_backs_off_exponentially_and_counts() {
  Rig r;
  for (int i = 0; i < 4; ++i) r.radio.script.push_back(transport::ChannelState::Busy);
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text), r.now);
  r.run(3000);
  TEST_ASSERT_EQUAL_UINT32(5, r.radio.checks);
  TEST_ASSERT_EQUAL_UINT32(4, r.mac.stats().channelBusy);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
  // After the k-th busy, the wait is in [1, 1 + CW_k) slots with CW = 16, 32, 64, 64.
  const uint32_t cw[] = {16, 32, 64, 64};
  for (int k = 0; k < 4; ++k) {
    const uint32_t gap = r.radio.checkTimes[k + 1] - r.radio.checkTimes[k];
    TEST_ASSERT_TRUE(gap >= SLOT);
    TEST_ASSERT_TRUE(gap <= cw[k] * SLOT);
  }
}

void test_error_from_channel_check_is_treated_as_busy() {
  Rig r;
  r.radio.script.push_back(transport::ChannelState::Error);
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text), r.now);
  r.run(1000);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().channelErrors);
  TEST_ASSERT_EQUAL_UINT32(2, r.radio.checks);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
}

void test_unreliable_frame_sent_once_and_seq_consumed_once() {
  Rig r;
  r.mac.enqueue(TxClass::Heartbeat, r.packet(protocol::MessageType::Ping), r.now);
  r.mac.enqueue(TxClass::Heartbeat, r.packet(protocol::MessageType::Pong, false, 12), r.now);
  r.run(1000);
  TEST_ASSERT_EQUAL_UINT32(2, r.radio.sent.size());
  TEST_ASSERT_EQUAL_UINT16(100, r.sentSeq(0));
  TEST_ASSERT_EQUAL_UINT16(101, r.sentSeq(1));
  TEST_ASSERT_EQUAL_UINT16(102, r.mac.nextSeq());
  TEST_ASSERT_EQUAL_UINT32(2, r.rec.count('T'));
  TEST_ASSERT_EQUAL_UINT32(0, r.mac.queue().size());
}

void test_reliable_frame_retries_identically_then_gives_up() {
  Rig r;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(5000);  // nobody ACKs
  const size_t attempts = 1 + link_config::TEXT_MAX_RETRIES;
  TEST_ASSERT_EQUAL_UINT32(attempts, r.radio.sent.size());
  for (size_t i = 1; i < attempts; ++i) {
    TEST_ASSERT_TRUE(r.radio.sent[i].bytes == r.radio.sent[0].bytes);  // same seq + timestamp
    // Retry k waits for the ACK timeout after TX done, then a backoff that grows with k.
    const uint32_t gap = r.radio.sent[i].atMs - r.radio.sent[i - 1].atMs;
    const uint32_t minGap = r.radio.txMs + link_config::ACK_TIMEOUT_MS + link_config::RETRY_BACKOFF_MIN_MS;
    const uint32_t maxGap = r.radio.txMs + link_config::ACK_TIMEOUT_MS +
                            (link_config::RETRY_BACKOFF_MAX_MS << (i - 1)) +
                            link_config::MAC_CW_MIN_SLOTS * SLOT + 2;
    TEST_ASSERT_TRUE(gap >= minGap);
    TEST_ASSERT_TRUE(gap <= maxGap);
  }
  TEST_ASSERT_EQUAL_UINT16(101, r.mac.nextSeq());  // one message, one seq
  TEST_ASSERT_EQUAL_UINT32(link_config::TEXT_MAX_RETRIES, r.mac.stats().retransmissions);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().retriesExhausted);
  TEST_ASSERT_EQUAL_UINT32(1, r.rec.count('X'));
  TEST_ASSERT_EQUAL(DropReason::RetriesExhausted, r.rec.evs.back().reason);
}

void test_ack_completes_delivery_and_duplicate_ack_is_unmatched() {
  Rig r;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(200);  // sent, waiting for the ACK
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
  TEST_ASSERT_TRUE(r.mac.queue().anyAwaitingAck());
  TEST_ASSERT_FALSE(r.mac.onAck(999, r.now));  // wrong seq
  TEST_ASSERT_TRUE(r.mac.onAck(100, r.now));
  TEST_ASSERT_FALSE(r.mac.onAck(100, r.now));  // duplicate ACK
  r.run(2000);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());  // no retry
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().delivered);
  TEST_ASSERT_EQUAL_UINT32(2, r.mac.stats().acksUnmatched);
  TEST_ASSERT_EQUAL_UINT32(1, r.rec.count('D'));
}

void test_late_ack_during_retry_backoff_still_delivers() {
  Rig r;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  // Run until the ACK timeout has passed and the retry is scheduled but not yet sent.
  while (r.mac.stats().ackTimeouts == 0) r.run(1);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
  TEST_ASSERT_TRUE(r.mac.onAck(100, r.now));
  r.run(3000);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().delivered);
  TEST_ASSERT_EQUAL_UINT32(0, r.mac.stats().retriesExhausted);
}

void test_only_acks_are_sent_while_waiting_for_an_ack() {
  Rig r;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(100);  // TEXT on air / done, now awaiting ACK
  TEST_ASSERT_TRUE(r.mac.queue().anyAwaitingAck());
  r.mac.enqueue(TxClass::Alert, r.packet(protocol::MessageType::Text), r.now);  // must wait
  r.mac.enqueue(TxClass::Control, r.packet(protocol::MessageType::Ack, false, 8), r.now);  // may go
  r.run(80);
  TEST_ASSERT_EQUAL_UINT32(2, r.radio.sent.size());
  TEST_ASSERT_EQUAL(protocol::MessageType::Ack, r.sentType(1));
  TEST_ASSERT_TRUE(r.mac.stats().holdsForAck >= 1);
  TEST_ASSERT_TRUE(r.mac.onAck(100, r.now));
  r.run(200);
  TEST_ASSERT_EQUAL_UINT32(3, r.radio.sent.size());  // the ALERT follows once the ACK is in
}

void test_better_class_preempts_a_frame_in_backoff() {
  // Find a seed whose first TEXT backoff is long enough to slip an ALERT in.
  for (uint32_t seed = 1; seed < 100; ++seed) {
    rngState = seed;
    Rig r;
    r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text), r.now);
    r.run(1);
    if (r.mac.state() != MacState::Backoff) continue;
    r.mac.enqueue(TxClass::Alert, r.packet(protocol::MessageType::Text), r.now);
    r.run(1000);
    TEST_ASSERT_EQUAL_UINT32(2, r.radio.sent.size());
    TEST_ASSERT_EQUAL(TxClass::Alert, r.rec.evs[0].cls);  // ALERT went first
    TEST_ASSERT_EQUAL(TxClass::Text, r.rec.evs[1].cls);
    TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().preempted);
    return;
  }
  TEST_FAIL_MESSAGE("no seed produced a backoff");
}

void test_low_class_does_not_start_if_better_frame_is_due_during_it() {
  Rig r;
  // A PONG becomes ready in 50 ms; a 64-byte TEXT (118 ms) would still be on air then.
  r.mac.enqueue(TxClass::Heartbeat, r.packet(protocol::MessageType::Pong, false, 12), r.now, 50);
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, false, 46), r.now);
  r.run(1000);
  TEST_ASSERT_EQUAL_UINT32(2, r.radio.sent.size());
  TEST_ASSERT_EQUAL(protocol::MessageType::Pong, r.sentType(0));
  TEST_ASSERT_TRUE(r.mac.stats().holdsForBetter >= 1);
  // The PONG left within its ready time + one backoff + check: never behind the TEXT.
  TEST_ASSERT_TRUE(r.rec.evs[0].ageMs <= 50 + link_config::MAC_CW_MIN_SLOTS * SLOT + r.radio.txMs + 2);
}

void test_priority_inversion_is_bounded_by_one_frame() {
  // An ALERT that arrives while a TEXT is already on air waits for that frame only.
  Rig r;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, false, 46), r.now);
  while (r.radio.sent.empty()) r.run(1);
  r.mac.enqueue(TxClass::Alert, r.packet(protocol::MessageType::Text, false, 4), r.now);
  for (int i = 0; i < 5; ++i) {
    r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, false, 46), r.now);
  }
  r.run(2000);
  TEST_ASSERT_EQUAL(TxClass::Alert, r.rec.evs[1].cls);
  TEST_ASSERT_TRUE(r.rec.evs[1].ageMs <= r.radio.txMs + link_config::MAC_CW_MIN_SLOTS * SLOT + r.radio.txMs + 2);
}

void test_stale_frames_expire_per_class() {
  Rig r;
  for (int i = 0; i < 2000; ++i) r.radio.script.push_back(transport::ChannelState::Busy);  // jammed
  r.mac.enqueue(TxClass::Heartbeat, r.packet(protocol::MessageType::Ping), r.now);
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(link_config::CLASS_POLICY[4].ttlMs + 100);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().expiredByClass[classIndex(TxClass::Heartbeat)]);
  r.run(link_config::CLASS_POLICY[5].ttlMs);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().expiredByClass[classIndex(TxClass::Text)]);
  TEST_ASSERT_EQUAL_UINT32(0, r.radio.sent.size());
  TEST_ASSERT_EQUAL_UINT32(0, r.mac.queue().size());
}

void test_duty_cycle_denial_defers_then_expires_without_transmitting() {
  Rig r(0);  // zero budget
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(link_config::CLASS_POLICY[5].ttlMs + 1000);
  TEST_ASSERT_EQUAL_UINT32(0, r.radio.sent.size());
  TEST_ASSERT_EQUAL_UINT32(0, r.radio.checks);  // no pointless channel checks either
  TEST_ASSERT_TRUE(r.mac.stats().dutyDeferrals >= 9);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().expiredByClass[classIndex(TxClass::Text)]);
  TEST_ASSERT_EQUAL_UINT16(100, r.mac.nextSeq());
}

void test_duty_cycle_is_charged_for_every_transmission() {
  Rig r(20);
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true, 10), r.now);
  r.run(5000);  // 4 attempts, no ACK
  const uint64_t one = r.radio.airtimeUs(protocol::PACKET_OVERHEAD + 10);
  TEST_ASSERT_EQUAL_UINT64(4 * one, r.duty.usedUs(r.now));
  TEST_ASSERT_EQUAL_UINT64(4 * one, r.mac.stats().airtimeChargedUs);
}

void test_tx_gate_drops_without_consuming_seq() {
  Rig r;
  r.radio.txEnabled = false;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text, true), r.now);
  r.run(1000);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().txBlockedByGate);
  TEST_ASSERT_EQUAL(DropReason::TxRefused, r.rec.evs.back().reason);
  TEST_ASSERT_EQUAL_UINT16(100, r.mac.nextSeq());
  TEST_ASSERT_EQUAL_UINT64(0, r.duty.usedUs(r.now));
}

void test_transient_start_failure_is_retried() {
  Rig r;
  r.radio.failNextStart = true;
  r.mac.enqueue(TxClass::Text, r.packet(protocol::MessageType::Text), r.now);
  r.run(1000);
  TEST_ASSERT_EQUAL_UINT32(1, r.mac.stats().txFailed);
  TEST_ASSERT_EQUAL_UINT32(1, r.radio.sent.size());
  TEST_ASSERT_EQUAL_UINT16(100, r.sentSeq(0));  // the failed start did not consume a seq
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_initial_backoff_is_random_within_contention_window);
  RUN_TEST(test_busy_channel_backs_off_exponentially_and_counts);
  RUN_TEST(test_error_from_channel_check_is_treated_as_busy);
  RUN_TEST(test_unreliable_frame_sent_once_and_seq_consumed_once);
  RUN_TEST(test_reliable_frame_retries_identically_then_gives_up);
  RUN_TEST(test_ack_completes_delivery_and_duplicate_ack_is_unmatched);
  RUN_TEST(test_late_ack_during_retry_backoff_still_delivers);
  RUN_TEST(test_only_acks_are_sent_while_waiting_for_an_ack);
  RUN_TEST(test_better_class_preempts_a_frame_in_backoff);
  RUN_TEST(test_low_class_does_not_start_if_better_frame_is_due_during_it);
  RUN_TEST(test_priority_inversion_is_bounded_by_one_frame);
  RUN_TEST(test_stale_frames_expire_per_class);
  RUN_TEST(test_duty_cycle_denial_defers_then_expires_without_transmitting);
  RUN_TEST(test_duty_cycle_is_charged_for_every_transmission);
  RUN_TEST(test_tx_gate_drops_without_consuming_seq);
  RUN_TEST(test_transient_start_failure_is_retried);
  return UNITY_END();
}
