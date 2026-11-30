// OLED status screen. Renders a StatusView; it never invents values: every field
// that has not been measured yet is shown as "-".
#pragma once

#include <stdint.h>

#include "field/field_format.h"
#ifdef POLYGLOT_FINALE
#include "display/oled_ui_finale.h"
#endif

namespace drivelink::display {

enum class LinkState : uint8_t {
  RadioOff,    // radio not initialised
  RadioFault,  // radio initialisation or DIO1 check failed
  Listening,   // radio up, no peer heard yet
  Connected,   // peer heard within the link timeout
  Lost,        // peer previously heard, now timed out
};

const char* linkStateName(LinkState s);

struct StatusView {
  uint32_t nodeId = 0;
  char role = '?';
  bool rfTxEnabled = false;
  int8_t txPowerDbm = 0;  // APC-selected conducted power

  bool hasPeer = false;
  uint32_t peerId = 0;
  LinkState link = LinkState::RadioOff;

  bool hasLastPacket = false;
  char lastMessage[16] = "";  // e.g. "PONG #12345"
  bool hasSeq = false;        // only DriveLink frames carry a sequence number
  uint16_t lastSeq = 0;

  // How WE hear the peer (last accepted packet).
  bool hasInbound = false;
  int16_t inRssiDbm = 0;
  float inSnrDb = 0.0f;
  // How the PEER hears US (from its PONG reports).
  bool hasOutbound = false;
  int16_t outRssiDbm = 0;
  float outSnrDb = 0.0f;

  bool hasRtt = false;
  uint32_t rttMs = 0;
  bool hasPdr = false;
  uint8_t pdrPercent = 0;
  uint32_t dutyPpm = 0;  // own duty cycle over the observation window

  uint32_t txCount = 0;   // frames actually transmitted
  uint32_t rxCount = 0;   // accepted DriveLink packets
  uint32_t badCount = 0;  // frames rejected as malformed
  uint32_t dupCount = 0;  // valid packets dropped as duplicate / too old

  // Test chat: the last two TEXT messages, "A>hello". Replace rows 6-7 once present.
  bool hasChat = false;
  char chatPrev[50] = "";  // role + ">" + up to 46 text bytes + NUL
  char chatLast[50] = "";

  // Short-lived notice on the bottom row (e.g. the PRG button's selected quick message).
  // Shown instead of row 7 while hasNotice is true; main clears it after a few seconds.
  bool hasNotice = false;
  char notice[26] = "";
};

// Starts the display. Returns false if the OLED does not acknowledge on I2C.
// Must run before any other Wire use (decision D-006).
bool begin();

// Full-white then framed test pattern, ~1 s; lets you spot dead pixels or a bad panel.
void selfTest();

// Draws the view into the RAM frame buffer only (no I2C, well under a millisecond) and
// marks every page dirty. pump() then sends it.
void render(const StatusView& view);

// Field-test layout (outdoor firmware): draws the pre-formatted rows into the RAM buffer.
void renderField(const field::FieldLines& lines);

// Armed layout: after a short intro animation the whole screen shows the latest TEXT message in a big
// font (slides in from the side it came from, flashes once), with a thin header and footer.
// Animated from view.nowMs, so call it ~10 times per second. RAM buffer only.
void renderArmed(const field::ArmedView& view);

// Panel contrast 0..255.
void setContrast(uint8_t level);

// Non-blocking refresh: sends at most ONE of the 8 display pages (128 bytes, ~3 ms of I2C
// at 400 kHz) per call. Call once per loop iteration. Returns true while pages remain.
// A full-buffer sendBuffer() would block the loop for ~25 ms.
bool pump();

}  // namespace drivelink::display
