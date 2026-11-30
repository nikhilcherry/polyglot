// Host unit tests for the per-sender duplicate filter.
#include <unity.h>

#include "link/duplicate_filter.h"

using namespace drivelink::link;

namespace {
constexpr uint32_t A = 0xC1E2B70C;
constexpr uint32_t B = 0xC1E2B358;
DuplicateFilter filter;
}  // namespace

void setUp() { filter.reset(); }
void tearDown() {}

void test_first_packet_is_new_and_repeat_is_duplicate() {
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 100, 5000, 1000));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 100, 5000, 1100));
}

void test_increasing_sequence_is_new() {
  for (uint16_t s = 10; s < 50; ++s) {
    TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, s, s * 1000u, s * 1000u));
  }
}

void test_late_packet_inside_window_accepted_once() {
  filter.check(A, 10, 1000, 1000);
  filter.check(A, 12, 1200, 1200);
  TEST_ASSERT_EQUAL(SeqVerdict::Late, filter.check(A, 11, 1100, 1300));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 11, 1100, 1400));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 10, 1000, 1500));
}

void test_window_edge() {
  filter.check(A, 100, 10000, 1000);
  filter.check(A, 100 + DuplicateFilter::WINDOW, 20000, 2000);
  // 100 is now exactly WINDOW behind: outside the window, same uptime era -> too old.
  TEST_ASSERT_EQUAL(SeqVerdict::TooOld, filter.check(A, 100, 10000, 3000));
  // One inside the window edge, never seen -> late.
  TEST_ASSERT_EQUAL(SeqVerdict::Late, filter.check(A, 101, 10100, 3100));
}

void test_sequence_wraps_around() {
  filter.check(A, 65534, 1000, 1000);
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 65535, 1100, 1100));
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 0, 1200, 1200));
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 1, 1300, 1300));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 65535, 1100, 1400));
}

void test_large_jump_forward_is_new_and_clears_window() {
  filter.check(A, 10, 1000, 1000);
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 500, 50000, 2000));
  TEST_ASSERT_EQUAL(SeqVerdict::Late, filter.check(A, 499, 49900, 2100));
}

void test_sender_restart_detected_by_uptime_going_backwards() {
  filter.check(A, 5000, 600000, 1000);  // sender up for 10 minutes
  // Rebooted: new random seq far behind, uptime now small.
  TEST_ASSERT_EQUAL(SeqVerdict::SenderRestarted, filter.check(A, 1000, 1500, 2000));
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 1001, 3500, 4000));
}

void test_delayed_old_packet_is_not_mistaken_for_restart() {
  filter.check(A, 5000, 600000, 1000);
  filter.check(A, 5100, 610000, 11000);
  // seq 5000-era packet resurfaces: older uptime, but far larger than the 1 s elapsed.
  TEST_ASSERT_EQUAL(SeqVerdict::TooOld, filter.check(A, 5050, 605000, 12000));
}

void test_old_seq_without_uptime_reset_is_rejected() {
  filter.check(A, 5000, 600000, 1000);
  TEST_ASSERT_EQUAL(SeqVerdict::TooOld, filter.check(A, 1000, 700000, 2000));
}

void test_state_expires_after_silence() {
  filter.check(A, 5000, 600000, 1000);
  const uint32_t later = 1000 + DuplicateFilter::STATE_EXPIRY_MS + 1;
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(A, 5000, 600000, later));
}

void test_senders_are_independent() {
  filter.check(A, 7, 1000, 1000);
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(B, 7, 1000, 1000));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 7, 1000, 1100));
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(B, 7, 1000, 1100));
}

void test_table_full_evicts_least_recently_seen() {
  for (uint32_t i = 0; i < DuplicateFilter::MAX_SENDERS; ++i) {
    filter.check(0x1000 + i, 1, 100, 1000 + i);  // sender 0x1000 is the oldest
  }
  filter.check(0x2000, 1, 100, 5000);  // forces an eviction
  // Survivor still tracked: repeat is a duplicate.
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(0x1001, 1, 100, 5100));
  // Evicted sender is unknown again, so its repeat is (unavoidably) accepted as new.
  TEST_ASSERT_EQUAL(SeqVerdict::New, filter.check(0x1000, 1, 100, 5200));
}

void test_millis_wraparound_does_not_break_expiry() {
  const uint32_t nearWrap = 0xFFFFFF00u;
  filter.check(A, 1, 100, nearWrap);
  // 0x200 ms later, after millis() wrapped: still fresh state, so a repeat is a duplicate.
  TEST_ASSERT_EQUAL(SeqVerdict::Duplicate, filter.check(A, 1, 100, nearWrap + 0x200u));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_first_packet_is_new_and_repeat_is_duplicate);
  RUN_TEST(test_increasing_sequence_is_new);
  RUN_TEST(test_late_packet_inside_window_accepted_once);
  RUN_TEST(test_window_edge);
  RUN_TEST(test_sequence_wraps_around);
  RUN_TEST(test_large_jump_forward_is_new_and_clears_window);
  RUN_TEST(test_sender_restart_detected_by_uptime_going_backwards);
  RUN_TEST(test_delayed_old_packet_is_not_mistaken_for_restart);
  RUN_TEST(test_old_seq_without_uptime_reset_is_rejected);
  RUN_TEST(test_state_expires_after_silence);
  RUN_TEST(test_senders_are_independent);
  RUN_TEST(test_table_full_evicts_least_recently_seen);
  RUN_TEST(test_millis_wraparound_does_not_break_expiry);
  return UNITY_END();
}
