// Serial and OLED text formats for the field-test firmware. Pure C++ (no Arduino), so the
// exact bytes the PC parser will see are covered by host tests.
//
// Three line families, all starting with a fixed tag (tools/outdoor_test/ftlog.py parses them;
// keep the two in step):
//
//   FH,<columns>                 CSV header of the FT lines (printed at boot and by /info)
//   FT,<board_ms>,<node>,<peer>,<kind>,<type>,<seq>,<dir>,<rssi_dbm>,<snr_db>,<tx_dbm>,
//      <air_meas_us>,<air_calc_us>,<lat_ms>,<status>
//        one row per event. kind = PKT | LINK | STATE. An EMPTY field means "not measured /
//        not applicable"; it is never 0. dir = TX | RX | empty.
//        air_meas_us = measured start-of-TX to TX_DONE (includes ~7 ms radio overhead, which
//        the duty-cycle limiter also charges); air_calc_us = datasheet time on air of the frame.
//        lat_ms: PONG rx = round-trip of our PING; TEXT DELIVERED = first transmission to ACK.
//   FS key=value ...             periodic summary of the cumulative counters
//   FI key=value ...             static identity / configuration (answer to /info and at boot)
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "field/field_tracker.h"
#include "protocol/message_types.h"

namespace drivelink::field {

template <typename T>
struct Maybe {
  bool has = false;
  T value{};
  Maybe() = default;
  Maybe(T v) : has(true), value(v) {}  // NOLINT: implicit on purpose, keeps call sites short
};

struct PktEvent {
  uint32_t atMs = 0;
  uint32_t nodeId = 0;
  Maybe<uint32_t> peerId;
  const char* kind = "PKT";
  const char* type = nullptr;  // nullptr -> empty
  Maybe<uint16_t> seq;
  const char* dir = nullptr;   // "TX", "RX" or nullptr
  Maybe<float> rssiDbm;
  Maybe<float> snrDb;
  Maybe<int> txDbm;
  Maybe<uint32_t> airMeasUs;
  Maybe<uint32_t> airCalcUs;
  Maybe<uint32_t> latencyMs;
  const char* status = "";
};

extern const char* const FT_COLUMNS;  // the text after "FH,"

// Return the number of characters written (excluding the NUL), truncating safely.
size_t formatFtHeader(char* buf, size_t n);
size_t formatEvent(char* buf, size_t n, const PktEvent& e);

// Datasheet time on air of one DriveLink frame of this type (TEXT and Polyglot need the payload length).
uint32_t frameBytes(protocol::MessageType type, size_t payloadLength);
uint32_t calcAirtimeUs(protocol::MessageType type, size_t payloadLength);

struct Summary {
  uint32_t atMs = 0;
  uint32_t nodeId = 0;
  Maybe<uint32_t> peerId;
  const char* state = "";     // NOPEERS | CONNECTED | LOST
  Quality quality = Quality::None;
  bool armed = false;
  uint32_t txFrames = 0;
  uint32_t rxOk = 0;          // frames accepted by the DriveLink pipeline
  uint32_t rxCrc = 0;         // LoRa payload CRC failures
  uint32_t rxHdr = 0;
  uint32_t rxMalformed = 0;
  uint32_t rxDup = 0;
  uint32_t rxMissing = 0;     // frames the peer numbered that we never heard (seq gaps)
  Maybe<float> rxDeliveryPct; // heard / (heard + missing)
  Maybe<uint8_t> pingPdrPct;  // our PINGs answered, cumulative
  uint32_t pingN = 0;
  Maybe<float> rssiIn, snrIn;     // how we hear the peer (average)
  Maybe<float> rssiOut, snrOut;   // how the peer hears us (its PONG reports, average)
  int txDbm = 0;
  float airTotalMs = 0.0f;    // measured on-air time since boot
  uint32_t dutyPpm = 0;       // limiter figure (charged airtime incl. overhead), rolling window
  Maybe<float> noiseDbm;
  uint32_t lossEvents = 0;
  uint32_t reconnects = 0;
  uint32_t outageMs = 0;      // total time spent in outages
  uint32_t gateBlocked = 0;
};
size_t formatSummary(char* buf, size_t n, const Summary& s);

struct Info {
  uint32_t nodeId = 0;
  char role = '?';
  bool armed = false;
  bool radioReady = false;
  bool oledOk = false;
};
size_t formatInfo(char* buf, size_t n, const Info& i);

// ---- OLED text, one string per display row -------------------------------------------
struct FieldView {
  char role = '?';
  uint32_t nodeId = 0;
  bool armed = false;
  const char* mode = "STBY";        // STBY | HOLD | ARM? | ARMED (set by the runtime from the arm state)
  bool hasSession = false;          // locally armed with a session timer
  uint32_t sessionRemainingS = 0;
  bool hasPeer = false;
  uint32_t peerId = 0;
  const char* state = "LISTENING";
  Maybe<int> rssiDbm;               // how WE hear the peer (last frame)
  Maybe<float> snrDb;
  Maybe<uint32_t> ageS;             // seconds since that frame
  bool stale = false;               // link not connected: the values above are old
  Maybe<int> outRssiDbm;            // how the PEER hears US (its PONG report)
  Maybe<float> outSnrDb;
  int txDbm = 0;
  Quality quality = Quality::None;
  uint32_t tx = 0;
  uint32_t rx = 0;
  Maybe<uint8_t> pdrPct;
  uint32_t lost = 0;
  uint32_t reconnects = 0;
  uint32_t dutyPpm = 0;
  const char* notice = nullptr;     // short-lived message for the bottom row
  const char* rxLine = nullptr;     // last frame received, e.g. "RX TEXT #12 B n3 u45s" (row 6)
  const char* txLine = nullptr;     // last frame sent, e.g. "TX TEXT #6 A n4 u60s ACK" (row 7, below notices)
  uint32_t logRows = 0;
  uint32_t uptimeS = 0;
};

struct FieldLines {
  char headerLeft[24];
  char headerRight[16];
  char peerLeft[24];
  char peerRight[14];
  char big[32];
  char age[12];
  char power[40];
  char outRight[16];
  char counts[26];
  char lossLeft[18];
  char dutyRight[14];
  char rxLine[28];                   // empty until a frame was received: row 6 then shows loss/duty
  char bottom[40];
};
void formatFieldLines(const FieldView& v, FieldLines& out);

// ---- Armed screen: the whole display shows the latest TEXT message, big -----------------------
// Pure layout helpers (host-tested); the drawing itself is display::renderArmed().
struct MsgLayout {
  uint8_t fontClass = 0;  // 0 = 10x20 font, one line of <= 12 chars; 1 = 7x13 bold, <= 3 lines of <= 18 chars
  uint8_t lines = 0;
  char line[3][20] = {};
};
// Chooses the font class and word-wraps `text` (too long even for 3 lines: the last line ends in "..").
void layoutMessage(const char* text, MsgLayout& out);

// Horizontal distance still to travel for a message that slides in over `durationMs`
// (ease-out: fast at first, settling at 0). distancePx at age 0, 0 once the age reaches the duration.
int slideOffsetPx(uint32_t ageMs, uint32_t durationMs, int distancePx);

struct ArmedView {
  char role = '?';
  const char* link = "LISTENING";   // LISTENING | CONNECTED | LOST | FAULT
  bool connected = false;
  Quality quality = Quality::None;
  bool hasSession = false;          // locally armed with a session timer
  uint32_t sessionRemainingS = 0;
  uint32_t nowMs = 0;               // animation clock
  uint32_t armedForMs = 0;          // time since the radio was armed (intro animation)
  bool hasMsg = false;              // a TEXT message was sent or received since arming
  bool outgoing = false;
  char from = '?';                  // role of the sender
  uint16_t seq = 0;
  char text[48] = "";
  const char* state = "";           // outgoing only: SENT | RTRY | ACK | FAIL
  uint32_t msgAgeMs = 0;            // time since the message appeared (slide-in / flash)
  Maybe<int> rssiDbm;               // how we hear the peer
  uint32_t tx = 0;
  uint32_t rx = 0;
  const char* notice = nullptr;     // short-lived footer message (MARK n, ...)
};

}  // namespace drivelink::field
