// Host tests: priority queue (classes, FIFO, readiness, supersede, eviction).
#include <unity.h>

#include "link/tx_queue.h"

using namespace drivelink;
using namespace drivelink::link;

namespace {

TxEntry make(TxClass cls, uint32_t enqueuedAt, uint32_t readyAt = 0, uint16_t key = 0,
             protocol::MessageType type = protocol::MessageType::Text) {
  TxEntry e;
  e.cls = cls;
  e.enqueuedAtMs = enqueuedAt;
  e.readyAtMs = readyAt;
  e.expiresAtMs = enqueuedAt + 10000;
  e.supersedeKey = key;
  e.packet.header.type = type;
  e.packet.payloadLength = 1;
  e.packet.payload[0] = static_cast<uint8_t>(enqueuedAt);
  return e;
}

TxQueue::Admit push(TxQueue& q, const TxEntry& e, TxEntry* droppedOut = nullptr) {
  TxEntry dropped;
  const TxQueue::Admit r = q.push(e, dropped, nullptr);
  if (droppedOut != nullptr) *droppedOut = dropped;
  return r;
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_best_is_highest_class_then_fifo() {
  TxQueue q;
  push(q, make(TxClass::Text, 1));
  push(q, make(TxClass::Heartbeat, 2));
  push(q, make(TxClass::Alert, 4));
  push(q, make(TxClass::Alert, 3));
  push(q, make(TxClass::Control, 5));

  const TxClass expected[] = {TxClass::Control, TxClass::Alert, TxClass::Alert, TxClass::Heartbeat,
                              TxClass::Text};
  const uint32_t expectedAt[] = {5, 3, 4, 2, 1};
  for (size_t i = 0; i < 5; ++i) {
    TxEntry* e = q.best(100);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL(expected[i], e->cls);
    TEST_ASSERT_EQUAL_UINT32(expectedAt[i], e->enqueuedAtMs);
    q.release(*e);
  }
  TEST_ASSERT_NULL(q.best(100));
  TEST_ASSERT_EQUAL_UINT32(0, q.size());
}

void test_not_ready_entries_are_skipped() {
  TxQueue q;
  push(q, make(TxClass::Alert, 0, 500));  // ready at 500
  push(q, make(TxClass::Text, 0, 0));
  TEST_ASSERT_EQUAL(TxClass::Text, q.best(100)->cls);
  TEST_ASSERT_TRUE(q.betterReadyBy(TxClass::Text, 500));
  TEST_ASSERT_FALSE(q.betterReadyBy(TxClass::Text, 499));
  TEST_ASSERT_FALSE(q.betterReadyBy(TxClass::Alert, 1000));  // not strictly better
  TEST_ASSERT_EQUAL(TxClass::Alert, q.best(500)->cls);
}

void test_readiness_survives_millis_wraparound() {
  TxQueue q;
  push(q, make(TxClass::Text, 0xFFFFFF00u, 0x00000010u));  // ready just after the wrap
  TEST_ASSERT_NULL(q.best(0xFFFFFFF0u));
  TEST_ASSERT_NOT_NULL(q.best(0x00000010u));
}

void test_supersede_replaces_only_unsent_same_type_and_key() {
  TxQueue q;
  TxEntry dropped;
  TEST_ASSERT_EQUAL(TxQueue::Admit::Queued,
                    push(q, make(TxClass::Heartbeat, 1, 0, 7, protocol::MessageType::Pong)));
  TEST_ASSERT_EQUAL(TxQueue::Admit::Replaced,
                    push(q, make(TxClass::Heartbeat, 2, 0, 7, protocol::MessageType::Pong), &dropped));
  TEST_ASSERT_EQUAL_UINT32(1, dropped.enqueuedAtMs);
  TEST_ASSERT_EQUAL_UINT32(1, q.size());
  TEST_ASSERT_EQUAL_UINT32(2, q.best(10)->enqueuedAtMs);

  // Different type, same key: both stay.
  TEST_ASSERT_EQUAL(TxQueue::Admit::Queued,
                    push(q, make(TxClass::Heartbeat, 3, 0, 7, protocol::MessageType::Ping)));
  // Key 0 never supersedes.
  TEST_ASSERT_EQUAL(TxQueue::Admit::Queued, push(q, make(TxClass::Text, 4)));
  TEST_ASSERT_EQUAL(TxQueue::Admit::Queued, push(q, make(TxClass::Text, 5)));
  TEST_ASSERT_EQUAL_UINT32(4, q.size());

  // An entry that has been transmitted is never superseded.
  q.best(10)->attempts = 1;  // the PONG (enqueued at 2) is the oldest HEARTBEAT
  TEST_ASSERT_EQUAL(TxQueue::Admit::Queued,
                    push(q, make(TxClass::Heartbeat, 6, 0, 7, protocol::MessageType::Pong)));
  TEST_ASSERT_EQUAL_UINT32(5, q.size());
}

void test_full_queue_evicts_newest_lowest_class_for_better_only() {
  TxQueue q;
  for (uint32_t i = 0; i < TxQueue::CAPACITY; ++i) push(q, make(TxClass::Text, 10 + i));
  TEST_ASSERT_EQUAL_UINT32(TxQueue::CAPACITY, q.size());

  // Same class: refused (low-priority traffic cannot push out its own kind).
  TEST_ASSERT_EQUAL(TxQueue::Admit::Full, push(q, make(TxClass::Text, 100)));

  // Better class: the NEWEST text goes, the oldest keeps its place.
  TxEntry dropped;
  TEST_ASSERT_EQUAL(TxQueue::Admit::Evicted, push(q, make(TxClass::Alert, 101), &dropped));
  TEST_ASSERT_EQUAL(TxClass::Text, dropped.cls);
  TEST_ASSERT_EQUAL_UINT32(10 + TxQueue::CAPACITY - 1, dropped.enqueuedAtMs);
  TEST_ASSERT_EQUAL_UINT32(TxQueue::CAPACITY, q.size());
  TEST_ASSERT_EQUAL(TxClass::Alert, q.best(1000)->cls);
}

void test_active_entry_is_never_evicted() {
  TxQueue q;
  TxEntry* first = nullptr;
  TxEntry dropped;
  q.push(make(TxClass::Text, 1), dropped, &first);
  first->state = EntryState::Active;  // on air
  for (uint32_t i = 1; i < TxQueue::CAPACITY; ++i) push(q, make(TxClass::Alert, 10 + i));
  // The TEXT is the worst class, but it is on air: an ALERT is evicted instead.
  TEST_ASSERT_EQUAL(TxQueue::Admit::Evicted, push(q, make(TxClass::Control, 50), &dropped));
  TEST_ASSERT_EQUAL(TxClass::Alert, dropped.cls);
  TEST_ASSERT_EQUAL(EntryState::Active, first->state);
  TEST_ASSERT_EQUAL(TxClass::Text, first->cls);
  // Nothing worse than ALERT left except the active TEXT: another ALERT is refused.
  TEST_ASSERT_EQUAL(TxQueue::Admit::Full, push(q, make(TxClass::Alert, 60)));
}

void test_find_sent_matches_reliable_transmitted_frames_only() {
  TxQueue q;
  TxEntry* e = nullptr;
  TxEntry dropped;
  TxEntry reliable = make(TxClass::Text, 1);
  reliable.packet.header.flags = protocol::FLAG_ACK_REQUESTED;
  reliable.packet.header.seq = 42;
  q.push(reliable, dropped, &e);
  TEST_ASSERT_NULL(q.findSent(42));  // not transmitted yet
  e->encoded = true;
  e->attempts = 1;
  e->state = EntryState::AwaitingAck;
  TEST_ASSERT_EQUAL_PTR(e, q.findSent(42));
  TEST_ASSERT_NULL(q.findSent(43));
  TEST_ASSERT_TRUE(q.anyAwaitingAck());
  e->packet.header.flags = 0;  // unreliable frames are never matched by an ACK
  TEST_ASSERT_NULL(q.findSent(42));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_best_is_highest_class_then_fifo);
  RUN_TEST(test_not_ready_entries_are_skipped);
  RUN_TEST(test_readiness_survives_millis_wraparound);
  RUN_TEST(test_supersede_replaces_only_unsent_same_type_and_key);
  RUN_TEST(test_full_queue_evicts_newest_lowest_class_for_better_only);
  RUN_TEST(test_active_entry_is_never_evicted);
  RUN_TEST(test_find_sent_matches_reliable_transmitted_frames_only);
  return UNITY_END();
}
