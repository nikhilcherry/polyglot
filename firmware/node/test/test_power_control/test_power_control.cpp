// Host tests: Adaptive Power Control.
#include <unity.h>

#include "link/power_control.h"

using namespace drivelink::link;

namespace {

ApcConfig cfg() {
  return ApcConfig{-9, 0, 0, 10.0f, 3.0f, 3, -7.5f, -121.0f, 1};
}

ApcCycleInput report(float marginDb, int8_t powerUsed) {
  ApcCycleInput in;
  in.anyReport = true;
  in.worstMarginDb = marginDb;
  in.powerUsedDbm = powerUsed;
  return in;
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_starts_at_initial_power() {
  PowerControl apc(cfg());
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

void test_margin_is_worse_of_snr_and_rssi() {
  PowerControl apc(cfg());
  TEST_ASSERT_EQUAL_FLOAT(17.5f, apc.marginDb(-40.0f, 10.0f));    // SNR-limited
  TEST_ASSERT_EQUAL_FLOAT(6.0f, apc.marginDb(-115.0f, 2.0f));     // RSSI-limited
}

void test_strong_link_decreases_in_bounded_steps_down_to_min() {
  PowerControl apc(cfg());
  TEST_ASSERT_EQUAL(ApcAction::Decrease, apc.onCycle(report(25.0f, 0)));
  TEST_ASSERT_EQUAL_INT8(-3, apc.currentDbm());  // capped at maxStep 3 dB, not 15 dB
  apc.onCycle(report(25.0f, -3));
  apc.onCycle(report(25.0f, -6));
  TEST_ASSERT_EQUAL_INT8(-9, apc.currentDbm());
  TEST_ASSERT_EQUAL(ApcAction::Hold, apc.onCycle(report(25.0f, -9)));  // clamped at min
  TEST_ASSERT_EQUAL_INT8(-9, apc.currentDbm());
}

void test_hysteresis_band_holds() {
  PowerControl apc(cfg());
  TEST_ASSERT_EQUAL(ApcAction::Hold, apc.onCycle(report(12.9f, 0)));
  TEST_ASSERT_EQUAL(ApcAction::Hold, apc.onCycle(report(7.1f, 0)));
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

void test_weak_link_increases_but_never_above_max() {
  ApcConfig c = cfg();
  c.initialDbm = -9;
  PowerControl apc(c);
  TEST_ASSERT_EQUAL(ApcAction::Increase, apc.onCycle(report(2.0f, -9)));
  TEST_ASSERT_EQUAL_INT8(-6, apc.currentDbm());
  for (int i = 0; i < 10; ++i) apc.onCycle(report(0.0f, apc.currentDbm()));
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

void test_adjusts_relative_to_power_used_for_the_report() {
  PowerControl apc(cfg());
  apc.onCycle(report(25.0f, 0));  // -> -3
  // Report for a ping sent at -3 dBm, margin 11.5: excess 1.5 is inside the band -> hold.
  apc.onCycle(report(11.5f, -3));
  TEST_ASSERT_EQUAL_INT8(-3, apc.currentDbm());
  // Report for a ping sent at -6 dBm (stale relative to current -3), margin 14.0: excess 4
  // -> step 3 from the power USED (-6), giving -9, not from the current -3.
  apc.onCycle(report(14.0f, -6));
  TEST_ASSERT_EQUAL_INT8(-9, apc.currentDbm());
}

void test_missing_peer_never_decreases_and_steps_up() {
  ApcConfig c = cfg();
  c.initialDbm = -9;
  PowerControl apc(c);
  ApcCycleInput in = report(30.0f, -9);  // strong report from one peer...
  in.anyMissed = true;                   // ...but another expected peer is missing
  TEST_ASSERT_EQUAL(ApcAction::StepUpOnLoss, apc.onCycle(in));
  TEST_ASSERT_EQUAL_INT8(-6, apc.currentDbm());
}

void test_misses_threshold() {
  ApcConfig c = cfg();
  c.initialDbm = -9;
  c.missesBeforeStepUp = 2;
  PowerControl apc(c);
  ApcCycleInput miss;
  miss.anyMissed = true;
  TEST_ASSERT_EQUAL(ApcAction::Hold, apc.onCycle(miss));
  TEST_ASSERT_EQUAL(ApcAction::StepUpOnLoss, apc.onCycle(miss));
  TEST_ASSERT_EQUAL_INT8(-6, apc.currentDbm());
}

void test_no_information_holds() {
  PowerControl apc(cfg());
  TEST_ASSERT_EQUAL(ApcAction::Hold, apc.onCycle(ApcCycleInput{}));
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

void test_link_lost_resets_to_max() {
  ApcConfig c = cfg();
  c.initialDbm = -9;
  PowerControl apc(c);
  TEST_ASSERT_EQUAL(ApcAction::ResetToMax, apc.onLinkLost());
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

void test_initial_power_is_clamped() {
  ApcConfig c = cfg();
  c.initialDbm = 20;  // misconfiguration must not exceed the ceiling
  PowerControl apc(c);
  TEST_ASSERT_EQUAL_INT8(0, apc.currentDbm());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_starts_at_initial_power);
  RUN_TEST(test_margin_is_worse_of_snr_and_rssi);
  RUN_TEST(test_strong_link_decreases_in_bounded_steps_down_to_min);
  RUN_TEST(test_hysteresis_band_holds);
  RUN_TEST(test_weak_link_increases_but_never_above_max);
  RUN_TEST(test_adjusts_relative_to_power_used_for_the_report);
  RUN_TEST(test_missing_peer_never_decreases_and_steps_up);
  RUN_TEST(test_misses_threshold);
  RUN_TEST(test_no_information_holds);
  RUN_TEST(test_link_lost_resets_to_max);
  RUN_TEST(test_initial_power_is_clamped);
  return UNITY_END();
}
