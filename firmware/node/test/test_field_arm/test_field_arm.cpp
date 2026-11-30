// Host tests: local PRG arming gesture, RAM log ring + dump framing, standalone OLED text.
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "config/field_config.h"
#include "field/arm_gesture.h"
#include "field/field_format.h"
#include "field/log_ring.h"

using namespace drivelink::field;

namespace {

constexpr ArmGestureConfig CFG{10000, 3000, 10000, 60000, 1500, 1000, 30};

// Drives the state machine at 1 ms resolution, like the main loop does.
struct Rig {
  ArmGesture g{CFG};
  uint32_t now = 0;
  int count[8] = {};
  void step(bool pressed, uint32_t ms) {
    for (uint32_t i = 0; i < ms; ++i, ++now) {
      const ArmAction a = g.update(pressed, now);
      count[static_cast<int>(a)]++;
    }
  }
  int n(ArmAction a) const { return count[static_cast<int>(a)]; }
  void bootUntil(uint32_t t) { step(false, t - now); }
  // The full deliberate sequence: hold 3.1 s, let go, click.
  void armSequence() {
    step(true, 3100);
    step(false, 500);
    step(true, 120);
    step(false, 100);
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

// ---- gesture ---------------------------------------------------------------------------------
void test_nothing_arms_by_itself() {
  Rig r;
  r.step(false, 120000);
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
}

void test_deliberate_hold_release_click_arms() {
  Rig r;
  r.bootUntil(11000);
  r.armSequence();
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::ShowConfirm));
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::Arm));
  TEST_ASSERT_EQUAL(ArmState::Armed, r.g.state());
  TEST_ASSERT_TRUE(r.g.localSession());
}

void test_hold_alone_never_arms() {
  Rig r;
  r.bootUntil(11000);
  r.step(true, 9000);      // held for 9 s without ever clicking
  r.step(false, 20000);
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
}

void test_short_presses_and_early_release_do_nothing() {
  Rig r;
  r.bootUntil(11000);
  for (int i = 0; i < 20; ++i) {
    r.step(true, 400 + i * 100);   // up to 2.3 s: never reaches the 3 s hold
    r.step(false, 300);
  }
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::ShowConfirm));
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
}

void test_confirm_times_out_without_a_click() {
  Rig r;
  r.bootUntil(11000);
  r.step(true, 3100);
  r.step(false, 11000);
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::ConfirmTimeout));
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
}

void test_long_press_instead_of_a_click_cancels() {
  Rig r;
  r.bootUntil(11000);
  r.step(true, 3100);
  r.step(false, 500);
  r.step(true, 1200);   // too long to be a click
  r.step(false, 100);
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::ConfirmCancel));
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
}

void test_button_held_at_power_up_never_counts() {
  Rig r;
  r.step(true, 25000);        // held through boot and the lockout (also the download-mode strap)
  TEST_ASSERT_EQUAL(ArmState::Lockout, r.g.state());
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::ShowConfirm));
  r.step(false, 200);         // released: only now does it become idle...
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
  r.step(true, 3100);         // ...and a fresh hold is needed
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::ShowConfirm));
}

void test_gesture_inside_the_boot_lockout_is_ignored() {
  Rig r;
  r.step(false, 2000);
  r.armSequence();            // 2 s .. 6 s after boot
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::ShowConfirm));
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::Arm));
}

void test_contact_bounce_does_not_start_a_hold() {
  Rig r;
  r.bootUntil(11000);
  for (int i = 0; i < 200; ++i) {      // 10 ms chatter, never stable for 30 ms
    r.step(true, 10);
    r.step(false, 10);
  }
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
}

void test_armed_session_ends_by_itself() {
  Rig r;
  r.bootUntil(11000);
  r.armSequence();
  TEST_ASSERT_EQUAL(ArmState::Armed, r.g.state());
  TEST_ASSERT_TRUE(r.g.sessionRemainingMs(r.now) > 59000);
  r.step(false, 59000);
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::DisarmTimeout));
  r.step(false, 2000);
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::DisarmTimeout));
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
}

void test_holding_while_armed_disarms_and_does_not_rearm() {
  Rig r;
  r.bootUntil(11000);
  r.armSequence();
  r.step(true, 1600);          // hold 1.6 s
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::DisarmHold));
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
  r.step(true, 6000);          // still holding: must not start an arming request from the same press
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::ShowConfirm));   // only the original request
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::Arm));
}

void test_click_while_armed_is_only_a_mark() {
  Rig r;
  r.bootUntil(11000);
  r.armSequence();
  r.step(true, 200);
  r.step(false, 200);
  r.step(true, 200);
  r.step(false, 200);
  TEST_ASSERT_EQUAL(2, r.n(ArmAction::Mark));
  TEST_ASSERT_EQUAL(ArmState::Armed, r.g.state());
  TEST_ASSERT_EQUAL(1, r.n(ArmAction::Arm));
}

void test_serial_arm_has_no_session_timer_and_serial_disarm_returns_to_idle() {
  Rig r;
  r.bootUntil(11000);
  r.g.externalArm(r.now);
  TEST_ASSERT_EQUAL(ArmState::Armed, r.g.state());
  TEST_ASSERT_FALSE(r.g.localSession());
  r.step(false, 120000);
  TEST_ASSERT_EQUAL(0, r.n(ArmAction::DisarmTimeout));
  r.g.externalDisarm();
  TEST_ASSERT_EQUAL(ArmState::Idle, r.g.state());
}

// ---- log ring --------------------------------------------------------------------------------
void test_ring_keeps_rows_in_order_and_counts_overwrites() {
  LogRow storage[4];
  LogRing ring(storage, 4);
  for (uint32_t i = 1; i <= 6; ++i) {
    PktEvent e;
    e.atMs = i * 100;
    e.type = "PING";
    e.dir = "TX";
    e.seq = static_cast<uint16_t>(i);
    e.status = "TX";
    ring.push(e);
  }
  TEST_ASSERT_EQUAL(4, ring.size());
  TEST_ASSERT_EQUAL_UINT32(2, ring.overwritten());
  TEST_ASSERT_EQUAL_UINT32(6, ring.totalPushed());
  PktEvent out;
  TEST_ASSERT_TRUE(ring.get(0, 0xC1E2B70C, out));
  TEST_ASSERT_EQUAL_UINT32(300, out.atMs);                 // oldest surviving row
  TEST_ASSERT_TRUE(ring.get(3, 0xC1E2B70C, out));
  TEST_ASSERT_EQUAL_UINT32(600, out.atMs);
  TEST_ASSERT_FALSE(ring.get(4, 0xC1E2B70C, out));
}

void test_ring_round_trips_a_row_through_the_ft_format() {
  LogRow storage[8];
  LogRing ring(storage, 8);
  PktEvent e;
  e.atMs = 20;
  e.peerId = 0xC1E2B70Cu;
  e.type = "PONG";
  e.seq = 777;
  e.dir = "RX";
  e.rssiDbm = -65.5f;
  e.snrDb = -11.75f;
  e.latencyMs = 142;
  e.status = "OK";
  e.nodeId = 0xC1E2B358;
  char live[200], replay[200];
  formatEvent(live, sizeof(live), e);
  ring.push(e);
  PktEvent out;
  TEST_ASSERT_TRUE(ring.get(0, 0xC1E2B358, out));
  formatEvent(replay, sizeof(replay), out);
  TEST_ASSERT_EQUAL_STRING(live, replay);
}

void test_ring_keeps_missing_fields_missing_and_zero_as_zero() {
  LogRow storage[4];
  LogRing ring(storage, 4);
  PktEvent e;
  e.atMs = 5;
  e.nodeId = 0xC1E2B70C;
  e.type = "PING";
  e.dir = "TX";
  e.seq = 0;          // a real zero
  e.txDbm = 0;        // a real zero
  e.status = "TX";    // no RSSI, no latency, no peer
  char live[200], replay[200];
  formatEvent(live, sizeof(live), e);
  ring.push(e);
  PktEvent out;
  ring.get(0, 0xC1E2B70C, out);
  formatEvent(replay, sizeof(replay), out);
  TEST_ASSERT_EQUAL_STRING(live, replay);
  TEST_ASSERT_FALSE(out.rssiDbm.has);
  TEST_ASSERT_TRUE(out.seq.has);
}

void test_string_pool_dedups_and_survives_overflow() {
  StringPool p;
  const uint8_t a = p.intern("OK");
  TEST_ASSERT_EQUAL(a, p.intern("OK"));
  TEST_ASSERT_EQUAL(0, p.intern(nullptr));
  TEST_ASSERT_EQUAL(0, p.intern(""));
  char name[16];
  for (int i = 0; i < 200; ++i) {
    snprintf(name, sizeof(name), "S%d", i);
    p.intern(name);
  }
  TEST_ASSERT_EQUAL_STRING("POOL_FULL", p.get(p.intern("S199")));
  TEST_ASSERT_EQUAL_STRING("OK", p.get(a));
}

void test_dump_framing_says_ram_and_not_persisted() {
  LogRow storage[4];
  LogRing ring(storage, 4);
  PktEvent e;
  e.status = "TX";
  for (int i = 0; i < 5; ++i) ring.push(e);
  char b[240], d[80];
  formatDumpBegin(b, sizeof(b), 0xC1E2B70C, ring, 123456);
  TEST_ASSERT_NOT_NULL(strstr(b, "FD begin node=C1E2B70C storage=RAM persisted=0 rows=4 overwritten=1 total=5"));
  TEST_ASSERT_NOT_NULL(strstr(b, "uptime_ms=123456"));
  formatDumpEnd(d, sizeof(d), 4, 2);
  TEST_ASSERT_EQUAL_STRING("FD end rows=4 skipped=2", d);
}

// ---- OLED text for the standalone modes ----------------------------------------------------------
void test_oled_shows_session_countdown_stale_marker_age_and_outbound() {
  FieldView v;
  v.role = 'A';
  v.nodeId = 0xC1E2B70C;
  v.armed = true;
  v.hasSession = true;
  v.sessionRemainingS = 1754;
  v.hasPeer = true;
  v.peerId = 0xC1E2B358;
  v.state = "LOST";
  v.rssiDbm = -100;
  v.snrDb = -10.5f;
  v.ageS = 134;
  v.stale = true;
  v.outRssiDbm = -101;
  v.outSnrDb = -9.0f;
  v.txDbm = -9;
  v.quality = Quality::Excellent;
  v.tx = 99999;
  v.rx = 99999;
  v.pdrPct = 100;
  v.lost = 12345;
  v.reconnects = 99;
  v.dutyPpm = 19999;
  v.logRows = 1200;
  v.uptimeS = 7300;
  FieldLines l;
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("ARM 29:14", l.headerRight);
  TEST_ASSERT_EQUAL_STRING("~-100dBm -10.5dB", l.big);
  TEST_ASSERT_EQUAL_STRING("2m", l.age);
  TEST_ASSERT_EQUAL_STRING("O-101/-9", l.outRight);
  TEST_ASSERT_EQUAL_STRING("RAM LOG 1200 UP 2h01m", l.bottom);
  TEST_ASSERT_TRUE(strlen(l.headerLeft) + strlen(l.headerRight) + 1 <= 25);
  TEST_ASSERT_TRUE(strlen(l.power) + strlen(l.outRight) + 1 <= 25);   // worst-case widths still fit
  TEST_ASSERT_TRUE(strlen(l.bottom) <= 25);
  TEST_ASSERT_TRUE(strlen(l.lossLeft) + strlen(l.dutyRight) + 1 <= 25);
}

void test_oled_notice_replaces_the_log_line_and_values_are_dashes_when_unmeasured() {
  FieldView v;
  v.notice = "CLICK = ARM RADIO  7s";
  v.mode = "ARM?";
  FieldLines l;
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("CLICK = ARM RADIO  7s", l.bottom);
  TEST_ASSERT_EQUAL_STRING("ARM?", l.headerRight);
  TEST_ASSERT_EQUAL_STRING("--dBm --dB", l.big);
  TEST_ASSERT_EQUAL_STRING("", l.age);
  TEST_ASSERT_EQUAL_STRING("O --", l.outRight);
}

void test_info_line_reports_local_arm_and_ram_log() {
  Info i;
  char buf[700];
  formatInfo(buf, sizeof(buf), i);
  TEST_ASSERT_NOT_NULL(strstr(buf, "local_arm=0"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "autoarm=0"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "log=RAM"));
}

void test_local_arm_is_off_unless_the_build_asks_for_it() {
  TEST_ASSERT_FALSE(drivelink::field_config::LOCAL_ARM);   // native tests compile without the flag
  TEST_ASSERT_TRUE(drivelink::field_config::LOCAL_ARM_HOLD_MS >= 3000);
  TEST_ASSERT_TRUE(drivelink::field_config::LOCAL_ARM_SESSION_MS <= 3600000);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_nothing_arms_by_itself);
  RUN_TEST(test_deliberate_hold_release_click_arms);
  RUN_TEST(test_hold_alone_never_arms);
  RUN_TEST(test_short_presses_and_early_release_do_nothing);
  RUN_TEST(test_confirm_times_out_without_a_click);
  RUN_TEST(test_long_press_instead_of_a_click_cancels);
  RUN_TEST(test_button_held_at_power_up_never_counts);
  RUN_TEST(test_gesture_inside_the_boot_lockout_is_ignored);
  RUN_TEST(test_contact_bounce_does_not_start_a_hold);
  RUN_TEST(test_armed_session_ends_by_itself);
  RUN_TEST(test_holding_while_armed_disarms_and_does_not_rearm);
  RUN_TEST(test_click_while_armed_is_only_a_mark);
  RUN_TEST(test_serial_arm_has_no_session_timer_and_serial_disarm_returns_to_idle);
  RUN_TEST(test_ring_keeps_rows_in_order_and_counts_overwrites);
  RUN_TEST(test_ring_round_trips_a_row_through_the_ft_format);
  RUN_TEST(test_ring_keeps_missing_fields_missing_and_zero_as_zero);
  RUN_TEST(test_string_pool_dedups_and_survives_overflow);
  RUN_TEST(test_dump_framing_says_ram_and_not_persisted);
  RUN_TEST(test_oled_shows_session_countdown_stale_marker_age_and_outbound);
  RUN_TEST(test_oled_notice_replaces_the_log_line_and_values_are_dashes_when_unmeasured);
  RUN_TEST(test_info_line_reports_local_arm_and_ram_log);
  RUN_TEST(test_local_arm_is_off_unless_the_build_asks_for_it);
  return UNITY_END();
}
