// Host tests: LoRa airtime calculation, airtime budget, duty-cycle limiter.
#include <unity.h>

#include "link/airtime_budget.h"
#include "link/duty_cycle.h"
#include "transport/lora_airtime.h"

using namespace drivelink;
using namespace drivelink::link;

void setUp() {}
void tearDown() {}

// Expected values computed by hand from the SX1261/2 datasheet formula (section 6.1.4).
void test_airtime_sf7_bw125_cr45_all_packet_types() {
  TEST_ASSERT_EQUAL_UINT32(51456, airtime_budget::PING_US);   // 18 B: 50.25 symbols
  TEST_ASSERT_EQUAL_UINT32(71936, airtime_budget::PONG_US);   // 30 B: 70.25 symbols
  TEST_ASSERT_EQUAL_UINT32(61696, airtime_budget::ACK_US);    // 24 B: 60.25 symbols
  TEST_ASSERT_EQUAL_UINT32(118016, airtime_budget::MAX_US);   // 64 B: 115.25 symbols
}

void test_airtime_sf12_with_ldro() {
  const transport::LoraModulation m{12, 125000, 5, 8, true, true, true};
  TEST_ASSERT_EQUAL_UINT32(1318912, transport::loraAirtimeUs(m, 18));  // 40.25 x 32.768 ms
}

void test_airtime_grows_in_coded_blocks() {
  const auto& m = airtime_budget::MODULATION;
  // Within one coded block (28 bits at SF7) the airtime does not change. Blocks =
  // ceil((8*PL + 16) / 28) at SF7 with CRC and explicit header: 16..19 bytes -> 6 blocks.
  TEST_ASSERT_EQUAL_UINT32(transport::loraAirtimeUs(m, 16), transport::loraAirtimeUs(m, 18));
  TEST_ASSERT_EQUAL_UINT32(transport::loraAirtimeUs(m, 19), transport::loraAirtimeUs(m, 18));
  TEST_ASSERT_TRUE(transport::loraAirtimeUs(m, 20) > transport::loraAirtimeUs(m, 19));  // 7 blocks
  TEST_ASSERT_TRUE(transport::loraAirtimeUs(m, 15) < transport::loraAirtimeUs(m, 16));  // 5 blocks
}

void test_budget_retries_and_two_node_load() {
  TEST_ASSERT_EQUAL_UINT32(4 * 118016u, airtime_budget::RELIABLE_MAX_WORST_SENDER_US);
  TEST_ASSERT_EQUAL_UINT32(51456u + 71936u, airtime_budget::PER_INTERVAL_TWO_NODE_US);
  // Worst case uses the shortest interval (9 s): 123.392 ms / 9 s = 13710 ppm = 1.371%.
  TEST_ASSERT_EQUAL_UINT64(13710, airtime_budget::TWO_NODE_WORST_PPM);
  // As charged by the limiter: + 8 ms TX overhead allowance per frame.
  TEST_ASSERT_EQUAL_UINT64(15488, airtime_budget::TWO_NODE_CHARGED_WORST_PPM);
}

void test_limiter_budget_and_denial() {
  DutyCycleLimiter d(3600000, 20);  // 2.0% of 1 h = 72 s
  TEST_ASSERT_EQUAL_UINT64(72000000ull, d.budgetUs());
  TEST_ASSERT_TRUE(d.allows(72000000, 1000));
  d.record(71000000, 1000);
  TEST_ASSERT_TRUE(d.allows(1000000, 2000));
  TEST_ASSERT_FALSE(d.allows(1000001, 2000));
  TEST_ASSERT_EQUAL_UINT32(1, d.deniedCount());
}

void test_limiter_window_rolls_off_conservatively() {
  DutyCycleLimiter d(3600000, 20);
  d.record(72000000, 0);
  TEST_ASSERT_FALSE(d.allows(1, 3599999));          // still inside the hour
  TEST_ASSERT_FALSE(d.allows(1, 3600000 + 1000));   // oldest slice still counted (conservative)
  TEST_ASSERT_TRUE(d.allows(1, 3600000 + 60000 + 1));  // one full slice later: expired
}

void test_limiter_usage_ppm() {
  DutyCycleLimiter d(3600000, 25);
  d.record(36000000, 10);  // 36 s in 1 h = 1%
  TEST_ASSERT_EQUAL_UINT32(10000, d.usedPpm(20));
}

void test_limiter_survives_millis_wraparound() {
  DutyCycleLimiter d(3600000, 20);
  d.record(70000000, 0xFFFFFF00u);
  // 0x200 ms later millis() has wrapped to a small value; usage must still be counted.
  TEST_ASSERT_FALSE(d.allows(3000000, 0x100u));
  TEST_ASSERT_TRUE(d.allows(2000000, 0x100u));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_airtime_sf7_bw125_cr45_all_packet_types);
  RUN_TEST(test_airtime_sf12_with_ldro);
  RUN_TEST(test_airtime_grows_in_coded_blocks);
  RUN_TEST(test_budget_retries_and_two_node_load);
  RUN_TEST(test_limiter_budget_and_denial);
  RUN_TEST(test_limiter_window_rolls_off_conservatively);
  RUN_TEST(test_limiter_usage_ppm);
  RUN_TEST(test_limiter_survives_millis_wraparound);
  return UNITY_END();
}
