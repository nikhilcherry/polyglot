#include "oled_ui.h"

#include <Arduino.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <cstring>

#include "drivelink_version.h"
#include "hardware/board_config.h"

namespace drivelink::display {

namespace {

constexpr uint8_t OLED_ADDR = 0x3C;
constexpr uint8_t LINE_HEIGHT = 8;  // u8g2_font_5x8: 25 chars x 8 lines on 128x64

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, board::OLED_SCL,
                                         board::OLED_SDA);
bool present = false;
constexpr uint8_t PAGES = 8;        // 64 rows / 8 rows per page
uint8_t nextPage = PAGES;           // PAGES = nothing left to send
#ifdef POLYGLOT_FINALE
FinaleLines lastFinaleLines;
#endif

void drawLine(uint8_t row, const char* text) {
  oled.drawStr(0, LINE_HEIGHT * (row + 1) - 1, text);
}

void drawRight(uint8_t row, const char* text) {
  oled.drawStr(128 - oled.getStrWidth(text), LINE_HEIGHT * (row + 1) - 1, text);
}

}  // namespace

const char* linkStateName(LinkState s) {
  switch (s) {
    case LinkState::RadioOff:   return "RADIO OFF";
    case LinkState::RadioFault: return "RADIO FAULT";
    case LinkState::Listening:  return "LISTENING";
    case LinkState::Connected:  return "CONNECTED";
    case LinkState::Lost:       return "LOST";
  }
  return "?";
}

bool begin() {
  // U8g2 starts Wire on the OLED pins itself; it hangs if Wire was started first (D-006).
  oled.begin();
#ifdef POLYGLOT_FINALE
  lastFinaleLines = {};
#endif
  Wire.beginTransmission(OLED_ADDR);
  present = (Wire.endTransmission() == 0);
  return present;
}

void selfTest() {
  if (!present) return;
  oled.clearBuffer();
  oled.drawBox(0, 0, 128, 64);
  oled.sendBuffer();
  delay(400);

  oled.clearBuffer();
  oled.drawFrame(0, 0, 128, 64);
  oled.setFont(u8g2_font_6x10_tf);
  oled.drawStr(28, 28, "OLED TEST");
  oled.drawStr(16, 44, "DRIVELINK v");
  oled.drawStr(82, 44, DRIVELINK_VERSION);
  oled.sendBuffer();
  delay(600);
}

void render(const StatusView& v) {
  if (!present) return;
  char line[32];

  oled.clearBuffer();
  oled.setFont(u8g2_font_5x8_tf);

  snprintf(line, sizeof(line), "DRIVELINK v%s", DRIVELINK_VERSION);
  drawLine(0, line);
  const char* tx = v.rfTxEnabled ? "TX:ON" : "TX:OFF";
  oled.drawStr(128 - oled.getStrWidth(tx), LINE_HEIGHT - 1, tx);

  // Row 1: identity and the APC-selected conducted power.
  snprintf(line, sizeof(line), "NODE %c %08lX", v.role, static_cast<unsigned long>(v.nodeId));
  drawLine(1, line);
  snprintf(line, sizeof(line), "%ddBm", v.txPowerDbm);
  drawRight(1, line);

  // Row 2: peer and connection status.
  if (v.hasPeer) {
    snprintf(line, sizeof(line), "PEER %08lX", static_cast<unsigned long>(v.peerId));
  } else {
    snprintf(line, sizeof(line), "PEER -");
  }
  drawLine(2, line);
  drawRight(2, linkStateName(v.link));

  // Row 3: last message and round-trip time.
  snprintf(line, sizeof(line), "MSG %s", v.hasLastPacket ? v.lastMessage : "-");
  drawLine(3, line);
  if (v.hasRtt) {
    snprintf(line, sizeof(line), "RTT %lums", static_cast<unsigned long>(v.rttMs));
  } else {
    snprintf(line, sizeof(line), "RTT -");
  }
  drawRight(3, line);

  // Row 4: inbound quality (how we hear the peer) and delivery ratio.
  if (v.hasInbound) {
    snprintf(line, sizeof(line), "IN %d %.1fdB", v.inRssiDbm, static_cast<double>(v.inSnrDb));
  } else {
    snprintf(line, sizeof(line), "IN -");
  }
  drawLine(4, line);
  if (v.hasPdr) {
    snprintf(line, sizeof(line), "PDR%u%%", v.pdrPercent);
  } else {
    snprintf(line, sizeof(line), "PDR -");
  }
  drawRight(4, line);

  // Row 5: outbound quality (how the peer hears us) and own duty cycle.
  if (v.hasOutbound) {
    snprintf(line, sizeof(line), "OUT %d %.1fdB", v.outRssiDbm, static_cast<double>(v.outSnrDb));
  } else {
    snprintf(line, sizeof(line), "OUT -");
  }
  drawLine(5, line);
  snprintf(line, sizeof(line), "DC%lu.%02lu%%", static_cast<unsigned long>(v.dutyPpm / 10000),
           static_cast<unsigned long>((v.dutyPpm / 100) % 100));
  drawRight(5, line);

  if (v.hasChat) {  // rows 6-7: last two chat messages (truncated to the screen width)
    drawLine(6, v.chatPrev);
    drawLine(7, v.hasNotice ? v.notice : v.chatLast);
    nextPage = 0;
    return;
  }

  // Row 6: sequence number and rejection counters.
  char seq[8] = "-";
  if (v.hasSeq) snprintf(seq, sizeof(seq), "%u", v.lastSeq);
  snprintf(line, sizeof(line), "SEQ %-5s BAD %lu DUP %lu", seq, static_cast<unsigned long>(v.badCount),
           static_cast<unsigned long>(v.dupCount));
  drawLine(6, line);

  // Row 7: packet counters.
  snprintf(line, sizeof(line), "TX %lu   RX %lu", static_cast<unsigned long>(v.txCount),
           static_cast<unsigned long>(v.rxCount));
  drawLine(7, v.hasNotice ? v.notice : line);

  nextPage = 0;
}

#ifdef POLYGLOT_FINALE
void renderFinale(const FinaleView& view) {
  if (!present || nextPage < PAGES) return; // finish all eight pages before redrawing
  const auto lines = finaleLines(view);
  if (std::memcmp(lines.row, lastFinaleLines.row, sizeof(lines.row)) == 0) return;
  lastFinaleLines = lines;
  oled.clearBuffer();
  oled.setFont(u8g2_font_5x8_tf);
  for (uint8_t row = 0; row < 8; ++row) drawLine(row, lines.row[row]);
  nextPage = 0;
}
#endif

void renderField(const field::FieldLines& l) {
  if (!present) return;
  oled.clearBuffer();
  oled.setFont(u8g2_font_5x8_tf);
  drawLine(0, l.headerLeft);
  drawRight(0, l.headerRight);
  drawLine(1, l.peerLeft);
  drawRight(1, l.peerRight);
  // RSSI / SNR in a bold 13 px font so it can be read at arm's length in daylight.
  oled.setFont(u8g2_font_7x13B_tf);
  oled.drawStr(0, 30, l.big);
  oled.setFont(u8g2_font_5x8_tf);
  oled.drawStr(128 - oled.getStrWidth(l.age), 30, l.age);  // age of that RSSI/SNR
  drawLine(4, l.power);
  drawRight(4, l.outRight);                                 // how the peer hears us
  drawLine(5, l.counts);
  if (l.rxLine[0] != '\0') {
    drawLine(6, l.rxLine);                                  // last frame received (type, seq, text)
  } else {
    drawLine(6, l.lossLeft);
    drawRight(6, l.dutyRight);
  }
  drawLine(7, l.bottom);                                    // notice, else last frame sent, else log + uptime
  nextPage = 0;
}

namespace {

constexpr uint32_t ARMED_INTRO_MS = 1000;       // intro animation, then the message screen
constexpr uint32_t ARMED_INTRO_GROW_MS = 450;   // frame grows from the centre to the full screen
constexpr uint32_t MSG_SLIDE_MS = 350;
constexpr uint32_t MSG_FLASH_MS = 140;          // inverted (white) while it just arrived
constexpr int MSG_TOP = 12;                     // message area: y 12..53, between header and footer
constexpr int MSG_HEIGHT = 42;

void drawStrRight(int baselineY, const char* text) {
  oled.drawStr(128 - oled.getStrWidth(text), baselineY, text);
}

void drawStrCentered(int baselineY, const char* text, int dx) {
  oled.drawStr((128 - oled.getStrWidth(text)) / 2 + dx, baselineY, text);
}

float easeOutCubic(float t) {
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  const float u = 1.0f - t;
  return 1.0f - u * u * u;
}

int signalBars(field::Quality q) {
  switch (q) {
    case field::Quality::Excellent: return 4;
    case field::Quality::Good:      return 3;
    case field::Quality::Marginal:  return 2;
    case field::Quality::Poor:      return 1;
    case field::Quality::None:      return 0;
  }
  return 0;
}

void drawSignalBars(int x, int bars) {
  for (int i = 0; i < 4; ++i) {
    const int h = 2 + 2 * i;
    const int bx = x + i * 5;
    if (i < bars) oled.drawBox(bx, 8 - h, 3, h);
    else oled.drawHLine(bx, 7, 3);
  }
}

void drawArmedIntro(const field::ArmedView& v) {
  const float e = easeOutCubic(static_cast<float>(v.armedForMs) / static_cast<float>(ARMED_INTRO_GROW_MS));
  const int w = 12 + static_cast<int>(116.0f * e);
  const int h = 6 + static_cast<int>(58.0f * e);
  const int x = (128 - w) / 2;
  const int y = (64 - h) / 2;
  oled.drawRFrame(x, y, w, h, 3);
  if (h >= 14) oled.drawRFrame(x + 2, y + 2, w - 4, h - 4, 2);
  if (v.armedForMs >= ARMED_INTRO_GROW_MS) {
    oled.setFont(u8g2_font_10x20_tf);
    drawStrCentered(34, "ARMED", 0);
    oled.setFont(u8g2_font_5x8_tf);
    if (((v.armedForMs - ARMED_INTRO_GROW_MS) / 150) % 2 == 0) drawStrCentered(50, "RADIO ON", 0);
  }
}

void drawArmedHeader(const field::ArmedView& v) {
  oled.setFont(u8g2_font_5x8_tf);
  oled.drawDisc(4, 4, ((v.nowMs / 500) % 2 == 0) ? 3 : 2);  // pulsing "on air" dot
  char head[16];
  snprintf(head, sizeof(head), "ARMED %c", v.role);
  oled.drawStr(11, 7, head);
  if (v.hasSession) {
    char s[10];
    snprintf(s, sizeof(s), "%02lu:%02lu", static_cast<unsigned long>((v.sessionRemainingS / 60) % 100),
             static_cast<unsigned long>(v.sessionRemainingS % 60));
    oled.drawStr(66, 7, s);
  }
  drawSignalBars(109, signalBars(v.quality));
  oled.drawHLine(0, 10, 128);
}

void drawArmedWaiting(const field::ArmedView& v) {
  const int cx = 24;
  const int cy = MSG_TOP + MSG_HEIGHT / 2;
  for (int k = 0; k < 3; ++k) {  // ripples spreading from the antenna
    const int r = static_cast<int>((v.nowMs / 40 + static_cast<uint32_t>(k) * 7) % 21);
    if (r >= 2) oled.drawCircle(cx, cy, r);
  }
  oled.drawDisc(cx, cy, 2);
  static const char* const DOTS[] = {"", ".", "..", "..."};
  char t[16];
  snprintf(t, sizeof(t), "WAITING%s", DOTS[(v.nowMs / 400) % 4]);
  oled.setFont(u8g2_font_7x13B_tf);
  oled.drawStr(52, cy - 2, t);
  oled.setFont(u8g2_font_5x8_tf);
  oled.drawStr(52, cy + 10, v.connected ? "peer linked" : "no peer yet");
}

void drawArmedMessage(const field::ArmedView& v) {
  if (!v.hasMsg) {
    drawArmedWaiting(v);
    return;
  }
  field::MsgLayout lay;
  field::layoutMessage(v.text, lay);
  const int slide = field::slideOffsetPx(v.msgAgeMs, MSG_SLIDE_MS, 128);
  const int dx = v.outgoing ? -slide : slide;  // sent: enters from the left, received: from the right
  const bool flash = v.msgAgeMs < MSG_FLASH_MS;
  if (flash) {
    oled.drawBox(0, MSG_TOP, 128, MSG_HEIGHT);
    oled.setDrawColor(0);
  }
  if (lay.fontClass == 0) {
    oled.setFont(u8g2_font_10x20_tf);
    drawStrCentered(MSG_TOP + 28, lay.line[0], dx);
  } else {
    oled.setFont(u8g2_font_7x13B_tf);
    const int top = MSG_TOP + (MSG_HEIGHT - lay.lines * 13) / 2;
    for (uint8_t i = 0; i < lay.lines; ++i) drawStrCentered(top + 10 + i * 13, lay.line[i], dx);
  }
  oled.setDrawColor(1);
}

void drawArmedFooter(const field::ArmedView& v) {
  oled.setFont(u8g2_font_5x8_tf);
  oled.drawHLine(0, 54, 128);
  char left[32];
  char right[12] = "";
  if (v.notice != nullptr) {
    snprintf(left, sizeof(left), "%.25s", v.notice);
  } else if (v.hasMsg && v.outgoing) {
    snprintf(left, sizeof(left), "TX %c #%u", v.from, static_cast<unsigned>(v.seq));
    snprintf(right, sizeof(right), "%s", v.state);
  } else if (v.hasMsg) {
    if (v.rssiDbm.has) snprintf(left, sizeof(left), "RX %c #%u %ddBm", v.from, static_cast<unsigned>(v.seq), v.rssiDbm.value);
    else snprintf(left, sizeof(left), "RX %c #%u", v.from, static_cast<unsigned>(v.seq));
  } else {
    snprintf(left, sizeof(left), "TX%lu RX%lu", static_cast<unsigned long>(v.tx), static_cast<unsigned long>(v.rx));
  }
  if (!v.connected && v.notice == nullptr) {  // no link: blink the state where the ACK status would be
    snprintf(right, sizeof(right), "%s", ((v.nowMs / 500) % 2 == 0) ? v.link : "");
  }
  oled.drawStr(0, 63, left);
  drawStrRight(63, right);
}

}  // namespace

void renderArmed(const field::ArmedView& v) {
  if (!present) return;
  oled.clearBuffer();
  if (v.armedForMs < ARMED_INTRO_MS) {
    drawArmedIntro(v);
  } else {
    drawArmedHeader(v);
    drawArmedMessage(v);
    drawArmedFooter(v);
  }
  nextPage = 0;
}

void setContrast(uint8_t level) {
  if (present) oled.setContrast(level);
}

bool pump() {
  if (!present || nextPage >= PAGES) return false;
  oled.updateDisplayArea(0, nextPage, 16, 1);  // one page: 16 tiles x 8 px
  nextPage++;
  return nextPage < PAGES;
}

}  // namespace drivelink::display
