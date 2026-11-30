// Host tests: field-test mode logic (tx gate, sequence-loss tracking, connection tracking,
// quality label, serial line formats). No hardware involved.
#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "config/field_config.h"
#include "field/field_format.h"
#include "field/field_tracker.h"
#include "field/tx_gate.h"
#include "transport/lora_airtime.h"

using namespace drivelink;
using namespace drivelink::field;

namespace {

class FakeTransport : public transport::Transport {
 public:
  int sends = 0;
  transport::Status begin() override { return transport::Status::Ok; }
  const char* name() const override { return "fake"; }
  size_t maxFrameSize() const override { return 255; }
  transport::Status startSend(const uint8_t*, size_t) override { sends++; return transport::Status::Ok; }
  transport::TxProgress pollSend() override { return transport::TxProgress::Done; }
  bool receive(transport::RxFrame&) override { return false; }
  uint32_t airtimeUs(size_t) const override { return 1000; }
};

}  // namespace

void setUp() {}
void tearDown() {}

// ---- TxGate -------------------------------------------------------------------------
void test_gate_starts_disarmed_and_blocks() {
  FakeTransport t;
  TxGate g(t);
  const uint8_t b[4] = {1, 2, 3, 4};
  TEST_ASSERT_FALSE(g.armed());
  TEST_ASSERT_EQUAL(transport::Status::TxDisabled, g.startSend(b, 4));
  TEST_ASSERT_EQUAL(0, t.sends);  // nothing reached the radio
  TEST_ASSERT_EQUAL_UINT32(1, g.blockedCount());
}

void test_gate_passes_after_arm_and_blocks_again_after_disarm() {
  FakeTransport t;
  TxGate g(t);
  const uint8_t b[4] = {};
  g.arm();
  TEST_ASSERT_EQUAL(transport::Status::Ok, g.startSend(b, 4));
  TEST_ASSERT_EQUAL(1, t.sends);
  g.disarm();
  TEST_ASSERT_EQUAL(transport::Status::TxDisabled, g.startSend(b, 4));
  TEST_ASSERT_EQUAL(1, t.sends);
}

// ---- SeqTracker ---------------------------------------------------------------------
void test_seq_consecutive_has_no_loss() {
  SeqTracker s(2000);
  for (uint16_t q = 100; q < 110; ++q) s.onAccepted(q);
  TEST_ASSERT_EQUAL_UINT32(10, s.received());
  TEST_ASSERT_EQUAL_UINT32(0, s.missing());
  TEST_ASSERT_EQUAL_FLOAT(100.0f, s.deliveryPercent());
}

void test_seq_gap_counts_missing_frames() {
  SeqTracker s(2000);
  s.onAccepted(10);
  s.onAccepted(11);
  s.onAccepted(15);  // 12, 13, 14 never heard
  TEST_ASSERT_EQUAL_UINT32(3, s.missing());
  TEST_ASSERT_EQUAL_UINT32(6, s.expected());
  TEST_ASSERT_EQUAL_FLOAT(50.0f, s.deliveryPercent());
}

void test_seq_wraps_at_65535() {
  SeqTracker s(2000);
  s.onAccepted(65534);
  s.onAccepted(65535);
  s.onAccepted(0);
  s.onAccepted(2);  // 1 missing
  TEST_ASSERT_EQUAL_UINT32(1, s.missing());
}

void test_seq_late_frame_repays_a_missing_one() {
  SeqTracker s(2000);
  s.onAccepted(1);
  s.onAccepted(4);  // 2, 3 missing
  s.onAccepted(2);  // arrives late
  TEST_ASSERT_EQUAL_UINT32(1, s.missing());
}

void test_seq_big_jump_is_a_peer_restart_not_loss() {
  SeqTracker s(2000);
  s.onAccepted(100);
  s.onAccepted(101);
  s.onAccepted(40000);
  TEST_ASSERT_EQUAL_UINT32(0, s.missing());
  TEST_ASSERT_EQUAL_UINT32(1, s.restarts());
  s.onAccepted(40002);  // counting continues from the new base
  TEST_ASSERT_EQUAL_UINT32(1, s.missing());
}

void test_seq_no_data_has_no_percentage() {
  SeqTracker s(2000);
  TEST_ASSERT_FALSE(s.hasDeliveryPercent());
}

void test_seq_duplicates_are_counted_separately() {
  SeqTracker s(2000);
  s.onAccepted(5);
  s.onDuplicate();
  s.onDuplicate();
  TEST_ASSERT_EQUAL_UINT32(2, s.duplicates());
  TEST_ASSERT_EQUAL_UINT32(1, s.received());
}

// ---- ConnectionTracker --------------------------------------------------------------
void test_never_connected_is_not_a_loss() {
  ConnectionTracker c;
  c.update(false, 1000);
  c.update(false, 50000);
  TEST_ASSERT_EQUAL_UINT32(0, c.lossEvents());
  TEST_ASSERT_FALSE(c.inOutage());
}

void test_loss_and_reconnect_are_tracked_with_durations() {
  ConnectionTracker c;
  c.update(true, 1000);
  c.update(false, 5000);   // lost
  TEST_ASSERT_EQUAL_UINT32(1, c.lossEvents());
  TEST_ASSERT_EQUAL_UINT32(2000, c.currentOutageMs(7000));
  c.update(true, 9000);    // back after 4 s
  TEST_ASSERT_EQUAL_UINT32(1, c.reconnects());
  TEST_ASSERT_EQUAL_UINT32(4000, c.longestOutageMs());
  c.update(false, 20000);
  c.update(true, 21000);   // 1 s
  TEST_ASSERT_EQUAL_UINT32(2, c.lossEvents());
  TEST_ASSERT_EQUAL_UINT32(2, c.reconnects());
  TEST_ASSERT_EQUAL_UINT32(5000, c.totalOutageMs(30000));
  TEST_ASSERT_EQUAL_UINT32(4000, c.longestOutageMs());
}

void test_repeated_lost_updates_count_one_event() {
  ConnectionTracker c;
  c.update(true, 0);
  for (uint32_t t = 100; t < 1000; t += 100) c.update(false, t);
  TEST_ASSERT_EQUAL_UINT32(1, c.lossEvents());
}

// ---- Quality ------------------------------------------------------------------------
void test_quality_none_without_connection_or_data() {
  QualityInput in;
  TEST_ASSERT_EQUAL(Quality::None, estimateQuality(in));
  in.connected = true;
  TEST_ASSERT_EQUAL(Quality::None, estimateQuality(in));  // connected but nothing measured
  in.hasMargin = true;
  in.marginDb = 30;
  in.connected = false;
  TEST_ASSERT_EQUAL(Quality::None, estimateQuality(in));
}

void test_quality_takes_the_worse_of_margin_and_pdr() {
  QualityInput in;
  in.connected = true;
  in.hasMargin = true;
  in.marginDb = 25;
  in.hasPdr = true;
  in.pdrPercent = 100;
  TEST_ASSERT_EQUAL(Quality::Excellent, estimateQuality(in));
  in.pdrPercent = 85;
  TEST_ASSERT_EQUAL(Quality::Good, estimateQuality(in));
  in.pdrPercent = 60;
  TEST_ASSERT_EQUAL(Quality::Marginal, estimateQuality(in));
  in.pdrPercent = 100;
  in.marginDb = 2;
  TEST_ASSERT_EQUAL(Quality::Poor, estimateQuality(in));
}

// ---- Formats ------------------------------------------------------------------------
void test_event_line_marks_missing_fields_as_empty_not_zero() {
  PktEvent e;
  e.atMs = 1234;
  e.nodeId = 0xC1E2B70C;
  e.type = "PING";
  e.dir = "TX";
  e.status = "TX";
  char buf[200];
  formatEvent(buf, sizeof(buf), e);
  TEST_ASSERT_EQUAL_STRING("FT,1234,C1E2B70C,,PKT,PING,,TX,,,,,,,TX", buf);
}

void test_event_line_full_row() {
  PktEvent e;
  e.atMs = 20;
  e.nodeId = 0xC1E2B358;
  e.peerId = 0xC1E2B70Cu;
  e.type = "PONG";
  e.seq = 777;
  e.dir = "RX";
  e.rssiDbm = -65.5f;
  e.snrDb = 11.75f;
  e.latencyMs = 142;
  e.status = "OK";
  char buf[200];
  formatEvent(buf, sizeof(buf), e);
  TEST_ASSERT_EQUAL_STRING("FT,20,C1E2B358,C1E2B70C,PKT,PONG,777,RX,-65.5,11.75,,,,142,OK", buf);
}

void test_event_line_column_count_matches_header() {
  PktEvent e;
  char line[200];
  char head[200];
  formatEvent(line, sizeof(line), e);
  formatFtHeader(head, sizeof(head));
  int commasLine = 0, commasHead = 0;
  for (const char* p = line; *p; ++p) commasLine += *p == ',';
  for (const char* p = head; *p; ++p) commasHead += *p == ',';
  TEST_ASSERT_EQUAL(commasHead, commasLine);
}

void test_format_never_overflows_a_small_buffer() {
  PktEvent e;
  e.type = "PONG";
  e.status = "OK";
  char buf[10];
  const size_t n = formatEvent(buf, sizeof(buf), e);
  TEST_ASSERT_EQUAL(9, n);
  TEST_ASSERT_EQUAL(0, buf[9]);
}

void test_frame_sizes_match_the_budget_tables() {
  TEST_ASSERT_EQUAL_UINT32(18, frameBytes(protocol::MessageType::Ping, 0));
  TEST_ASSERT_EQUAL_UINT32(30, frameBytes(protocol::MessageType::Pong, 0));
  TEST_ASSERT_EQUAL_UINT32(26, frameBytes(protocol::MessageType::Ack, 0));
  TEST_ASSERT_EQUAL_UINT32(31, frameBytes(protocol::MessageType::Polyglot, 13));
  TEST_ASSERT_EQUAL_UINT32(33, frameBytes(protocol::MessageType::Polyglot, 15));
  TEST_ASSERT_EQUAL_UINT32(71936, calcAirtimeUs(protocol::MessageType::Polyglot, 13));
  TEST_ASSERT_EQUAL_UINT32(71936, calcAirtimeUs(protocol::MessageType::Polyglot, 15));
  TEST_ASSERT_EQUAL_UINT32(18 + 10, frameBytes(protocol::MessageType::Text, 10));
  TEST_ASSERT_EQUAL_UINT32(64, frameBytes(protocol::MessageType::Text, 500));  // clamped to the packet limit
  TEST_ASSERT_TRUE(calcAirtimeUs(protocol::MessageType::Text, 46) > calcAirtimeUs(protocol::MessageType::Ping, 0));
}

void test_info_line_reports_the_radio_configuration() {
  Info i;
  i.nodeId = 0xC1E2B70C;
  i.role = 'A';
  i.radioReady = true;
  char buf[600];
  formatInfo(buf, sizeof(buf), i);
  TEST_ASSERT_NOT_NULL(strstr(buf, "node=C1E2B70C"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "armed=0"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "freq_mhz=866.000"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "bw_khz=125.0"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "sf=7 cr=5 preamble=8 crc=1"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "tx_min=-9 tx_max=0"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "duty_enf_permille=20"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "max_packet=64"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "field="));
}

void test_summary_line_leaves_unmeasured_values_empty() {
  Summary s;
  s.atMs = 5000;
  s.nodeId = 0xC1E2B70C;
  s.state = "NOPEERS";
  char buf[700];
  formatSummary(buf, sizeof(buf), s);
  TEST_ASSERT_NOT_NULL(strstr(buf, " peer= "));
  TEST_ASSERT_NOT_NULL(strstr(buf, " rssi_in= "));
  TEST_ASSERT_NOT_NULL(strstr(buf, " ping_pdr_pct= "));
  TEST_ASSERT_NOT_NULL(strstr(buf, " rx_delivery_pct= "));
  TEST_ASSERT_NOT_NULL(strstr(buf, "quality=NONE"));
}

void test_oled_lines_fit_the_display_and_show_dashes_when_unmeasured() {
  FieldView v;
  v.role = 'B';
  v.nodeId = 0xC1E2B358;
  FieldLines l;
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("--dBm --dB", l.big);
  TEST_ASSERT_EQUAL_STRING("PEER -", l.peerLeft);
  TEST_ASSERT_EQUAL_STRING("STBY", l.headerRight);
  TEST_ASSERT_NOT_NULL(strstr(l.counts, "PDR-"));
  v.armed = true;
  v.mode = "ARMED";
  v.hasPeer = true;
  v.peerId = 0xC1E2B70C;
  v.state = "CONNECTED";
  v.rssiDbm = -65;
  v.snrDb = 12.0f;
  v.txDbm = -3;
  v.quality = Quality::Good;
  v.tx = 12345;
  v.rx = 12345;
  v.pdrPct = 100;
  v.lost = 123;
  v.reconnects = 5;
  v.dutyPpm = 1234;
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("-65dBm 12.0dB", l.big);
  TEST_ASSERT_EQUAL_STRING("TX-3dBm Q:GOOD", l.power);
  TEST_ASSERT_EQUAL_STRING("ARMED", l.headerRight);
  TEST_ASSERT_EQUAL_STRING("TX12345 RX12345 PDR100%", l.counts);
  TEST_ASSERT_EQUAL_STRING("DC0.12%", l.dutyRight);
  // 5x8 font on a 128 px display: 25 characters per row, left + right text must fit together.
  TEST_ASSERT_TRUE(strlen(l.headerLeft) + strlen(l.headerRight) + 1 <= 25);
  TEST_ASSERT_TRUE(strlen(l.peerLeft) + strlen(l.peerRight) + 1 <= 25);
  TEST_ASSERT_TRUE(strlen(l.lossLeft) + strlen(l.dutyRight) + 1 <= 25);
  TEST_ASSERT_TRUE(strlen(l.counts) <= 25);
  TEST_ASSERT_TRUE(strlen(l.power) <= 25);
}

void test_oled_shows_last_frames_and_notice_wins_the_bottom_row() {
  FieldView v;
  FieldLines l;
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("", l.rxLine);  // nothing received yet: row 6 keeps loss / duty
  TEST_ASSERT_NOT_NULL(strstr(l.bottom, "RAM LOG"));

  v.rxLine = "RX TEXT #12 B n3 u45s";
  v.txLine = "TX TEXT #6 A n4 u60s ACK";
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("RX TEXT #12 B n3 u45s", l.rxLine);
  TEST_ASSERT_EQUAL_STRING("TX TEXT #6 A n4 u60s ACK", l.bottom);

  v.notice = "MARK 3";
  formatFieldLines(v, l);
  TEST_ASSERT_EQUAL_STRING("MARK 3", l.bottom);

  v.notice = nullptr;
  v.rxLine = "RX TEXT #65535 B n99999 u99999s extra";  // far too long for the 25-character row
  v.txLine = "TX TEXT #65535 A n99999 u99999s RTRY and more";
  formatFieldLines(v, l);
  TEST_ASSERT_TRUE(strlen(l.rxLine) <= 25);
  TEST_ASSERT_TRUE(strlen(l.bottom) <= 25);
}

void test_armed_layout_picks_big_font_for_short_messages() {
  MsgLayout l;
  layoutMessage("A n7 u315s", l);
  TEST_ASSERT_EQUAL_UINT8(0, l.fontClass);
  TEST_ASSERT_EQUAL_UINT8(1, l.lines);
  TEST_ASSERT_EQUAL_STRING("A n7 u315s", l.line[0]);
  layoutMessage("123456789012", l);  // exactly the 12 characters of the big font
  TEST_ASSERT_EQUAL_UINT8(0, l.fontClass);
  layoutMessage("1234567890123", l);  // one more: medium font
  TEST_ASSERT_EQUAL_UINT8(1, l.fontClass);
}

void test_armed_layout_wraps_at_spaces_and_hard_breaks_long_words() {
  MsgLayout l;
  layoutMessage("hello world from drivelink", l);
  TEST_ASSERT_EQUAL_UINT8(1, l.fontClass);
  TEST_ASSERT_EQUAL_UINT8(2, l.lines);
  TEST_ASSERT_EQUAL_STRING("hello world from", l.line[0]);
  TEST_ASSERT_EQUAL_STRING("drivelink", l.line[1]);

  // A 46-byte message (the protocol maximum) without spaces fills three lines, nothing is lost.
  layoutMessage("0123456789012345678901234567890123456789012345", l);
  TEST_ASSERT_EQUAL_UINT8(3, l.lines);
  TEST_ASSERT_EQUAL_STRING("012345678901234567", l.line[0]);
  TEST_ASSERT_EQUAL_STRING("890123456789012345", l.line[1]);
  TEST_ASSERT_EQUAL_STRING("6789012345", l.line[2]);
}

void test_armed_layout_marks_text_that_does_not_fit_and_never_overflows() {
  MsgLayout l;
  layoutMessage("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", l);  // 72 chars
  TEST_ASSERT_EQUAL_UINT8(3, l.lines);
  for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE(strlen(l.line[i]) <= 18);
  TEST_ASSERT_EQUAL_CHAR('.', l.line[2][strlen(l.line[2]) - 1]);
  layoutMessage("", l);  // empty text: one empty line, no crash
  TEST_ASSERT_EQUAL_UINT8(1, l.lines);
  TEST_ASSERT_EQUAL_STRING("", l.line[0]);
}

void test_message_slide_starts_far_away_slows_down_and_ends_at_zero() {
  TEST_ASSERT_EQUAL_INT(128, slideOffsetPx(0, 350, 128));
  TEST_ASSERT_EQUAL_INT(0, slideOffsetPx(350, 350, 128));
  TEST_ASSERT_EQUAL_INT(0, slideOffsetPx(5000, 350, 128));
  TEST_ASSERT_EQUAL_INT(0, slideOffsetPx(10, 0, 128));  // no duration: already there
  int prev = 129;
  for (uint32_t t = 0; t <= 350; t += 10) {
    const int o = slideOffsetPx(t, 350, 128);
    TEST_ASSERT_TRUE(o <= prev);
    TEST_ASSERT_TRUE(o >= 0);
    prev = o;
  }
  TEST_ASSERT_TRUE(slideOffsetPx(175, 350, 128) < 32);  // ease-out: most of the distance is covered early
}

void test_field_firmware_is_not_autoarmed_by_default() {
  TEST_ASSERT_FALSE(drivelink::field_config::AUTOARM);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_gate_starts_disarmed_and_blocks);
  RUN_TEST(test_gate_passes_after_arm_and_blocks_again_after_disarm);
  RUN_TEST(test_seq_consecutive_has_no_loss);
  RUN_TEST(test_seq_gap_counts_missing_frames);
  RUN_TEST(test_seq_wraps_at_65535);
  RUN_TEST(test_seq_late_frame_repays_a_missing_one);
  RUN_TEST(test_seq_big_jump_is_a_peer_restart_not_loss);
  RUN_TEST(test_seq_no_data_has_no_percentage);
  RUN_TEST(test_seq_duplicates_are_counted_separately);
  RUN_TEST(test_never_connected_is_not_a_loss);
  RUN_TEST(test_loss_and_reconnect_are_tracked_with_durations);
  RUN_TEST(test_repeated_lost_updates_count_one_event);
  RUN_TEST(test_quality_none_without_connection_or_data);
  RUN_TEST(test_quality_takes_the_worse_of_margin_and_pdr);
  RUN_TEST(test_event_line_marks_missing_fields_as_empty_not_zero);
  RUN_TEST(test_event_line_full_row);
  RUN_TEST(test_event_line_column_count_matches_header);
  RUN_TEST(test_format_never_overflows_a_small_buffer);
  RUN_TEST(test_frame_sizes_match_the_budget_tables);
  RUN_TEST(test_info_line_reports_the_radio_configuration);
  RUN_TEST(test_summary_line_leaves_unmeasured_values_empty);
  RUN_TEST(test_oled_lines_fit_the_display_and_show_dashes_when_unmeasured);
  RUN_TEST(test_oled_shows_last_frames_and_notice_wins_the_bottom_row);
  RUN_TEST(test_armed_layout_picks_big_font_for_short_messages);
  RUN_TEST(test_armed_layout_wraps_at_spaces_and_hard_breaks_long_words);
  RUN_TEST(test_armed_layout_marks_text_that_does_not_fit_and_never_overflows);
  RUN_TEST(test_message_slide_starts_far_away_slows_down_and_ends_at_zero);
  RUN_TEST(test_field_firmware_is_not_autoarmed_by_default);
  return UNITY_END();
}
