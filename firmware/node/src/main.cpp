// DriveLink V0.2 firmware entry point. Composition only: modules do the work.
//
// Stage P1.6: reliable two-node link. Every frame goes through the MAC (priority queue,
// CAD listen-before-talk with random backoff, duty-cycle limiter, APC power); TEXT is
// acknowledged and retried; duplicates are re-ACKed but delivered once.
//
// The loop never blocks on the radio: receive, channel checks and transmissions are polled.
// Each iteration does a bounded amount of work:
//   1. drain received frames (radio first, so ACKs and PONGs are timely)
//   2. link/MAC tick
//   3. at most SERIAL_BYTES_PER_LOOP bytes of serial input
//   4. log queued events (Serial has a 4 KB TX buffer, so printing does not stall)
//   5. at most one OLED page (~3 ms of I2C)
// The heartbeat reports the worst loop iteration time, so stalls are visible.
//
// Serial input: a typed line is sent as one TEXT message. Lines starting with '/' are
// commands: /stats prints the counters at once.
//
// PRG button (GPIO0): click = send the selected quick message (reliable TEXT, like a typed
// line); long press (>= 0.7 s) = select the next quick message, shown on the OLED bottom row.

#include <Arduino.h>
#include <esp_random.h>

#include "config/link_config.h"
#include "config/node_roles.h"
#include "config/radio_config.h"
#include "display/oled_ui.h"
#include "drivelink_version.h"
#include "hal/board.h"
#include "hardware/board_config.h"
#include "input/button.h"
#include "link/airtime_budget.h"
#include "link/duty_cycle.h"
#include "link/link_manager.h"
#include "link/peer_table.h"
#include "link/power_control.h"
#include "link/receive_pipeline.h"
#include "protocol/diag_payload.h"
#include "transport/lora_transport.h"
#include "app/field_runtime.h"
#include "field/tx_gate.h"

using namespace drivelink;

namespace {

namespace rc = radio_config;
namespace lc = link_config;

constexpr uint32_t DISPLAY_REFRESH_MS = 500;
constexpr uint32_t SERIAL_HEARTBEAT_MS = 10000;
constexpr size_t HEX_DUMP_MAX = 32;
constexpr size_t SERIAL_TX_BUFFER = 4096;
constexpr int SERIAL_BYTES_PER_LOOP = 64;
constexpr int RX_FRAMES_PER_LOOP = 4;

uint32_t hardwareRandom() { return esp_random(); }

// PRG button quick messages.
constexpr const char* QUICK_MESSAGES[] = {"RING", "OK", "Hello", "On my way", "Wait", "Help!"};
constexpr size_t QUICK_COUNT = sizeof(QUICK_MESSAGES) / sizeof(QUICK_MESSAGES[0]);
constexpr uint32_t BUTTON_SEND_COOLDOWN_MS = 1000;  // a click storm cannot flood the air
constexpr uint32_t NOTICE_SHOW_MS = 2500;

constexpr link::ApcConfig APC_CONFIG{
    rc::TX_POWER_MIN_DBM,     rc::TX_POWER_MAX_DBM,  rc::TX_POWER_INITIAL_DBM,
    rc::APC_TARGET_MARGIN_DB, rc::APC_HYSTERESIS_DB, rc::APC_MAX_STEP_DB,
    rc::APC_SNR_REQUIRED_DB,  rc::APC_SENSITIVITY_DBM, rc::APC_MISSES_BEFORE_STEP_UP,
};

hal::Identity identity;
display::StatusView view;
transport::LoraTransport lora;
#if DRIVELINK_FIELD_TEST
field::TxGate txGate(lora);  // field firmware: silent until the PC sends /arm
transport::Transport& linkTransport = txGate;
#else
transport::Transport& linkTransport = lora;
#endif
transport::RxFrame rxFrame;
link::DutyCycleLimiter duty(rc::DUTY_CYCLE_WINDOW_MS, rc::DUTY_CYCLE_ENFORCED_PERMILLE);
link::PowerControl apc(APC_CONFIG);
link::PeerTable peers(lc::LINK_TIMEOUT_MS, lc::PEER_FORGET_MS);
link::ReceivePipeline* pipeline = nullptr;  // created once the node ID is known
link::LinkManager* linkManager = nullptr;
bool oledOk = false;

// Previous values, so the loop can log changes as events.
link::LinkStats prevStats;
uint32_t prevTextCount = 0;
link::LinkState prevLinkState = link::LinkState::NoPeers;
int8_t prevPowerDbm = rc::TX_POWER_INITIAL_DBM;

// Serial line input.
char lineInput[protocol::MAX_PAYLOAD + 1];
size_t lineLen = 0;
bool lineOverflow = false;

// Loop timing (Task 4 evidence): worst iteration since the last heartbeat, and overall.
uint32_t loopMaxUs = 0;
uint32_t loopMaxEverUs = 0;
uint32_t oledPageMaxUs = 0;
uint32_t loopCount = 0;

input::ButtonDecoder prgButton;
size_t quickIndex = 0;
uint32_t lastButtonSendMs = 0;
bool buttonSentOnce = false;
uint32_t noticeUntilMs = 0;
bool forceRender = false;

char roleOf(uint32_t nodeId) { return node_roles::roleFor(nodeId); }

void ts(uint32_t now) { Serial.printf("[%8lu ms] ", static_cast<unsigned long>(now)); }

void printAirtimeRow(const char* name, size_t bytes, uint32_t ourUs) {
  const uint32_t libUs = lora.ready() ? lora.radioLibAirtimeUs(bytes) : 0;
  Serial.printf("  %-5s %3u B  %8.3f ms   RadioLib %8.3f ms  %s\n", name, static_cast<unsigned>(bytes),
                ourUs / 1000.0, libUs / 1000.0,
                !lora.ready() ? "(radio not ready)" : (libUs == ourUs ? "MATCH" : "MISMATCH"));
}

void printBanner(transport::Status radioStatus) {
  namespace ab = link::airtime_budget;
  Serial.println();
  Serial.printf("=== DriveLink v%s | protocol 0x%02X | stage %s ===\n", DRIVELINK_VERSION,
                PROTOCOL_VERSION, FIRMWARE_STAGE);
  Serial.printf("Node ID    : %08lX  role %c%s\n", static_cast<unsigned long>(identity.nodeId),
                identity.role,
                identity.role == node_roles::UNASSIGNED ? "  (UNKNOWN BOARD - add to node_roles.h)"
                                                        : "");
  Serial.printf("OLED       : %s\n", oledOk ? "OK (0x3C)" : "NOT FOUND");
  Serial.printf("Radio cfg  : %.3f MHz, BW %.1f kHz, SF%u, CR 4/%u, preamble %u, CRC %s\n",
                static_cast<double>(rc::FREQUENCY_MHZ), static_cast<double>(rc::BANDWIDTH_KHZ),
                rc::SPREADING_FACTOR, rc::CODING_RATE_DENOM, rc::PREAMBLE_SYMBOLS,
                rc::LORA_CRC_ON ? "on" : "off");
  Serial.printf("TX power   : APC %d..%d dBm CONDUCTED (not ERP), start %d dBm\n", rc::TX_POWER_MIN_DBM,
                rc::TX_POWER_MAX_DBM, rc::TX_POWER_INITIAL_DBM);
  Serial.printf("Traffic    : PING every %lu +/- %lu ms; duty limit %.1f%% enforced (%.1f%% regulatory), Tobs %lu s\n",
                static_cast<unsigned long>(rc::PING_INTERVAL_MS),
                static_cast<unsigned long>(rc::PING_JITTER_MS),
                rc::DUTY_CYCLE_ENFORCED_PERMILLE / 10.0, rc::DUTY_CYCLE_REGULATORY_PERMILLE / 10.0,
                static_cast<unsigned long>(rc::DUTY_CYCLE_WINDOW_MS / 1000));
  Serial.printf("MAC        : CAD %u sym (peak %u, min %u, exit->RX), slot %lu ms, CW %u..%u (ACK %u), "
                "ACK timeout %lu ms, TEXT retries %u\n",
                rc::CAD_SYMBOLS, rc::CAD_DET_PEAK, rc::CAD_DET_MIN, static_cast<unsigned long>(lc::MAC_SLOT_MS),
                lc::MAC_CW_MIN_SLOTS, lc::MAC_CW_MAX_SLOTS, lc::MAC_CW_CONTROL_SLOTS,
                static_cast<unsigned long>(lc::ACK_TIMEOUT_MS), lc::TEXT_MAX_RETRIES);
  Serial.printf("Approval   : %s\n", rc::SETTINGS_APPROVED ? "APPROVED" : "PENDING");
  Serial.printf("RF TX      : %s\n", rc::RF_TX_ENABLED ? "ENABLED" : "DISABLED (RF_TX_ENABLED=false)");
  Serial.printf("Radio      : %s %s (RadioLib code %d), DIO1 %s\n", lora.name(),
                transport::statusName(radioStatus), lora.lastRadioError(),
                lora.dio1Verified() ? "verified" : "NOT verified");
  Serial.println("Airtime (ours vs RadioLib getTimeOnAir):");
  printAirtimeRow("PING", ab::PING_BYTES, ab::PING_US);
  printAirtimeRow("PONG", ab::PONG_BYTES, ab::PONG_US);
  printAirtimeRow("ACK", ab::ACK_BYTES, ab::ACK_US);
  printAirtimeRow("MAX", ab::MAX_BYTES, ab::MAX_US);
  Serial.printf("  Reliable MAX TEXT, %u retries, worst case: sender %.3f ms, receiver (ACKs) %.3f ms\n",
                ab::TEXT_MAX_RETRIES, ab::RELIABLE_MAX_WORST_SENDER_US / 1000.0,
                ab::RELIABLE_WORST_RECEIVER_US / 1000.0);
  Serial.printf("  Two-node load: PING+PONG %.3f ms per interval -> worst %.3f%% (shortest interval)\n",
                ab::PER_INTERVAL_TWO_NODE_US / 1000.0, ab::TWO_NODE_WORST_PPM / 10000.0);
  Serial.printf("  Limiter charges +%.1f ms TX overhead per frame -> worst %.3f%%\n",
                rc::TX_OVERHEAD_ALLOWANCE_US / 1000.0, ab::TWO_NODE_CHARGED_WORST_PPM / 10000.0);
  if (lora.ready()) {
    Serial.printf("Noise floor: %.1f dBm (instantaneous channel RSSI)\n",
                  static_cast<double>(lora.channelRssiDbm()));
  }
}

void logFrame(const transport::RxFrame& f) {
  Serial.printf("[%8lu ms] RX raw %u B  RSSI %.1f dBm  SNR %.2f dB  |",
                static_cast<unsigned long>(f.receivedAtMs), static_cast<unsigned>(f.length),
                static_cast<double>(f.quality.rssiDbm), static_cast<double>(f.quality.snrDb));
  const size_t n = f.length < HEX_DUMP_MAX ? f.length : HEX_DUMP_MAX;
  for (size_t i = 0; i < n; ++i) Serial.printf(" %02X", f.data[i]);
  Serial.println(f.length > HEX_DUMP_MAX ? " ..." : "");
}

void logRxResult(const protocol::Packet& pkt, const link::RxResult& r) {
  Serial.printf("            -> %s", link::rxOutcomeName(r.outcome));
  if (r.outcome == link::RxOutcome::Malformed) {
    Serial.printf(" (%s)", protocol::decodeResultName(r.decodeResult));
  } else if (r.outcome == link::RxOutcome::Rejected) {
    Serial.printf(" (%s) %s from %08lX seq %u%s", link::seqVerdictName(r.seqVerdict),
                  protocol::messageTypeName(pkt.header.type), static_cast<unsigned long>(pkt.header.senderId),
                  pkt.header.seq,
                  r.seqVerdict == link::SeqVerdict::Duplicate && pkt.ackRequested() ? " -> re-ACK, not delivered" : "");
  } else if (r.outcome == link::RxOutcome::Accepted) {
    Serial.printf(" %s from %08lX seq %u [%s]", protocol::messageTypeName(pkt.header.type),
                  static_cast<unsigned long>(pkt.header.senderId), pkt.header.seq,
                  link::seqVerdictName(r.seqVerdict));
  }
  Serial.println();
}

void onFrame(const transport::RxFrame& f) {
  logFrame(f);
  protocol::Packet pkt;
  const link::RxResult r = pipeline->process(f.data, f.length, f.receivedAtMs, pkt);
  logRxResult(pkt, r);
#if DRIVELINK_FIELD_TEST
  const link::PeerInfo* before = r.outcome == link::RxOutcome::Accepted ? peers.find(pkt.header.senderId) : nullptr;
  const uint32_t rttSamplesBefore = before != nullptr ? before->rtt.samples : 0;
#endif
  if (r.outcome == link::RxOutcome::Accepted) {
    linkManager->onPacket(pkt, f.quality, f.receivedAtMs);
  } else if (r.outcome == link::RxOutcome::Rejected && r.seqVerdict == link::SeqVerdict::Duplicate) {
    linkManager->onDuplicate(pkt, f.quality, f.receivedAtMs);
  }
#if DRIVELINK_FIELD_TEST
  bool rttAdded = false;
  uint32_t rttMs = 0;
  if (r.outcome == link::RxOutcome::Accepted) {
    const link::PeerInfo* after = peers.find(pkt.header.senderId);
    if (after != nullptr && after->rtt.samples > rttSamplesBefore) {
      rttAdded = true;
      rttMs = after->rtt.lastMs;
    }
  }
  field_runtime::onFrame(f, pkt, r, rttAdded, rttMs, f.receivedAtMs);
#endif
}

// One line per MAC event. Formats are parsed by tools/bench/analyse_p16.py: keep them stable.
void logTxEvents() {
  link::TxEvent ev;
  while (linkManager->popEvent(ev)) {
#if DRIVELINK_FIELD_TEST
    field_runtime::onTxEvent(ev, lora.stats().txLastMeasuredUs);
#endif
    ts(ev.atMs);
    switch (ev.kind) {
      case link::TxEvent::Kind::Transmitted: {
        const uint32_t measured = lora.stats().txLastMeasuredUs;
        Serial.printf("TX %s seq %u try %u busy %u pwr %d dBm age %lu ms | on-air %.3f ms",
                      protocol::messageTypeName(ev.type), ev.seq, ev.attempts, ev.busyCount, ev.powerDbm,
                      static_cast<unsigned long>(ev.ageMs), measured / 1000.0);
        if (ev.type == protocol::MessageType::Text) Serial.printf(" \"%s\"", ev.text);
        Serial.println();
        break;
      }
      case link::TxEvent::Kind::Delivered:
        Serial.printf("DELIVERED %s seq %u tries %u age %lu ms ack-rtt %lu ms \"%s\"\n",
                      protocol::messageTypeName(ev.type), ev.seq, ev.attempts,
                      static_cast<unsigned long>(ev.ageMs), static_cast<unsigned long>(ev.sinceFirstTxMs),
                      ev.text);
        break;
      case link::TxEvent::Kind::Dropped:
        Serial.printf("DROPPED %s seq %u reason %s tries %u busy %u age %lu ms \"%s\"\n",
                      protocol::messageTypeName(ev.type), ev.seq, link::dropReasonName(ev.reason),
                      ev.attempts, ev.busyCount, static_cast<unsigned long>(ev.ageMs), ev.text);
        break;
    }
  }
  if (linkManager->eventsLost() > 0) {
    static uint32_t reported = 0;
    if (linkManager->eventsLost() != reported) {
      reported = linkManager->eventsLost();
      Serial.printf("WARNING: %lu MAC events not logged (ring overflow)\n", static_cast<unsigned long>(reported));
    }
  }
}

// Logs link-level changes by comparing counters with the previous loop iteration.
void logLinkEvents(uint32_t now) {
  const link::LinkStats& s = linkManager->stats();
  if (s.pongTimeouts != prevStats.pongTimeouts) {
    ts(now);
    Serial.printf("PONG timeout (%lu total)\n", static_cast<unsigned long>(s.pongTimeouts));
  }
  if (apc.currentDbm() != prevPowerDbm) {
    ts(now);
    Serial.printf("APC %s: %d -> %d dBm (conducted)\n", link::apcActionName(apc.lastAction()),
                  prevPowerDbm, apc.currentDbm());
    prevPowerDbm = apc.currentDbm();
  }
  const link::LinkState state = peers.overall(now);
  if (state != prevLinkState) {
    ts(now);
    Serial.printf("LINK %s -> %s\n", link::linkStateName(prevLinkState), link::linkStateName(state));
    prevLinkState = state;
  }
  prevStats = s;
}

void printStats(uint32_t now);

void handleLine(uint32_t now) {
  lineInput[lineLen] = '\0';
  if (lineInput[0] == '/') {
#if DRIVELINK_FIELD_TEST
    if (field_runtime::handleCommand(lineInput, now)) return;
#endif
    if (strcmp(lineInput, "/stats") == 0) {
      printStats(now);
    } else {
      ts(now);
      Serial.printf("unknown command %s (try /stats)\n", lineInput);
    }
    return;
  }
  const link::SubmitResult r = linkManager->sendText(lineInput, lineLen, now);
  ts(now);
  if (r == link::SubmitResult::Queued) {
    Serial.printf("CHAT %c -> \"%s\" (queued, %u in queue)%s\n", identity.role, lineInput,
                  static_cast<unsigned>(linkManager->mac().queue().size()), lineOverflow ? " TRUNCATED" : "");
  } else {
    Serial.printf("CHAT NOT QUEUED (%s): \"%s\"\n", link::submitResultName(r), lineInput);
  }
}

// Bounded: never more than SERIAL_BYTES_PER_LOOP bytes per call, so a flood of serial
// input cannot starve the radio. Bytes past MAX_PAYLOAD are dropped (line is truncated).
void pollSerial(uint32_t now) {
  for (int budget = SERIAL_BYTES_PER_LOOP; budget > 0 && Serial.available() > 0; --budget) {
    const int c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (lineLen < protocol::MAX_PAYLOAD) {
        lineInput[lineLen++] = static_cast<char>(c);
      } else {
        lineOverflow = true;
      }
      continue;
    }
    if (lineLen > 0) handleLine(now);
    lineLen = 0;
    lineOverflow = false;
  }
}

void showNotice(uint32_t now, const char* text) {
  snprintf(view.notice, sizeof(view.notice), "%s", text);
  view.hasNotice = true;
  noticeUntilMs = now + NOTICE_SHOW_MS;
  forceRender = true;
}

// Sampled every loop iteration (a GPIO read, no waiting).
void pollButton(uint32_t now) {
#if DRIVELINK_FIELD_TEST
  // Field builds: the quick-message button is disabled (a stray click must never transmit). PRG is
  // either inert or, with DRIVELINK_FIELD_LOCAL_ARM=1, the local arming gesture.
  field_runtime::pollButton(digitalRead(board::PRG_BUTTON) == LOW, now);
  return;
#endif
  const input::ButtonEvent e = prgButton.update(digitalRead(board::PRG_BUTTON) == LOW, now);
  char note[sizeof(view.notice)];
  if (e == input::ButtonEvent::LongPress) {
    quickIndex = (quickIndex + 1) % QUICK_COUNT;
    snprintf(note, sizeof(note), "BTN> %s", QUICK_MESSAGES[quickIndex]);
    showNotice(now, note);
    ts(now);
    Serial.printf("BUTTON long press: quick message %u/%u \"%s\"\n", static_cast<unsigned>(quickIndex + 1),
                  static_cast<unsigned>(QUICK_COUNT), QUICK_MESSAGES[quickIndex]);
  } else if (e == input::ButtonEvent::Click) {
    ts(now);
    if (buttonSentOnce && now - lastButtonSendMs < BUTTON_SEND_COOLDOWN_MS) {
      Serial.println("BUTTON click ignored (cooldown)");
      return;
    }
    const char* msg = QUICK_MESSAGES[quickIndex];
    const link::SubmitResult r = linkManager->sendText(msg, strlen(msg), now);
    lastButtonSendMs = now;
    buttonSentOnce = true;
    // RING / OK are a mute-unmute pair (ring_mute_ble.py): after one, arm the other so the next
    // click undoes it without a long press.
    if (strcmp(msg, "RING") == 0) quickIndex = 1;
    else if (strcmp(msg, "OK") == 0) quickIndex = 0;
    Serial.printf("BUTTON click -> CHAT %c -> \"%s\" (%s)\n", identity.role, msg, link::submitResultName(r));
    snprintf(note, sizeof(note), r == link::SubmitResult::Queued ? "sent> %s" : "FULL> %s", msg);
    showNotice(now, note);
  }
  if (view.hasNotice && static_cast<int32_t>(now - noticeUntilMs) >= 0) {
    view.hasNotice = false;
    forceRender = true;
  }
}

// One CHAT line per received TEXT (each message once), and the last two on the OLED.
void logChat(uint32_t now) {
  const link::TextEvent& t = linkManager->lastText();
  if (!t.valid || t.count == prevTextCount) return;
  prevTextCount = t.count;
  if (!t.outgoing) {
    ts(now);
    Serial.printf("CHAT %c <- %c \"%s\"  (seq %u)\n", identity.role, roleOf(t.peerId), t.text, t.seq);
  }
  // Scroll: previous last line moves up.
  snprintf(view.chatPrev, sizeof(view.chatPrev), "%s", view.chatLast);
  snprintf(view.chatLast, sizeof(view.chatLast), "%c>%s", t.outgoing ? identity.role : roleOf(t.peerId),
           t.text);
  view.hasChat = true;
}

display::LinkState toDisplay(link::LinkState s) {
  switch (s) {
    case link::LinkState::NoPeers:   return display::LinkState::Listening;
    case link::LinkState::Connected: return display::LinkState::Connected;
    case link::LinkState::Lost:      return display::LinkState::Lost;
  }
  return display::LinkState::Listening;
}

void updateView(uint32_t now) {
  const link::RxStats& rx = pipeline->stats();
  view.txPowerDbm = apc.currentDbm();
  view.link = lora.ready() ? toDisplay(peers.overall(now)) : display::LinkState::RadioFault;
  view.txCount = lora.stats().txFrames;
  view.rxCount = rx.accepted;
  view.badCount = rx.malformed;
  view.dupCount = rx.duplicates + rx.tooOld;
  view.dutyPpm = duty.usedPpm(now);

  const link::LinkEvent& last = linkManager->lastRx();
  view.hasLastPacket = last.valid;
  if (last.valid) {
    snprintf(view.lastMessage, sizeof(view.lastMessage), "%s #%u",
             protocol::messageTypeName(last.type), last.seq);
    view.hasSeq = true;
    view.lastSeq = last.seq;
  }

  const link::PeerInfo* p = peers.mostRecent();
  view.hasPeer = p != nullptr;
  if (p == nullptr) {
    view.hasInbound = view.hasOutbound = view.hasRtt = view.hasPdr = false;
    return;
  }
  view.peerId = p->id;
  view.hasInbound = p->inbound.valid;
  view.inRssiDbm = static_cast<int16_t>(p->inbound.rssiLastDbm);
  view.inSnrDb = p->inbound.snrLastDb;
  view.hasOutbound = p->outbound.valid;
  view.outRssiDbm = static_cast<int16_t>(p->outbound.rssiLastDbm);
  view.outSnrDb = p->outbound.snrLastDb;
  view.hasRtt = p->rtt.valid;
  view.rttMs = p->rtt.lastMs;
  view.hasPdr = p->pdrSamples > 0;
  view.pdrPercent = p->pdrPercent();
}

// Machine-readable counters (one "STATS" line), parsed by the bench analyser.
void printStats(uint32_t now) {
  const transport::LoraStats& s = lora.stats();
  const link::RxStats& d = pipeline->stats();
  const link::LinkStats& l = linkManager->stats();
  const link::MacStats& m = linkManager->macStats();
  ts(now);
  Serial.printf("STATS node %c txFrames %lu txAirMs %.1f txErr %lu rxFrames %lu crc %lu hdr %lu "
                "cadRuns %lu cadFree %lu cadDetected %lu cadErr %lu rxBusy %lu cadRxFrames %lu cadRxTimeouts %lu "
                "cadAvgUs %lu cadMaxUs %lu armedExpired %lu txStartUs %lu txStartMaxUs %lu txStageUs %lu "
                "accepted %lu malformed %lu duplicates %lu tooOld %lu "
                "textsQueued %lu textsRejected %lu textsSent %lu textsDelivered %lu textsFailed %lu textsReceived %lu "
                "dupSuppressed %lu acksSent %lu acksReceived %lu acksUnmatched %lu "
                "retx %lu ackTimeouts %lu retriesExhausted %lu channelBusy %lu dutyDeferrals %lu "
                "holdsBetter %lu holdsAck %lu preempted %lu expired %lu/%lu/%lu/%lu/%lu/%lu "
                "pongTimeouts %lu pingsSent %lu pongsReceived %lu "
                "dutyPpm %lu chargedMs %.1f loopMaxUs %lu oledPageMaxUs %lu\n",
                identity.role, static_cast<unsigned long>(s.txFrames), s.txMeasuredTotalUs / 1000.0,
                static_cast<unsigned long>(s.txErrors), static_cast<unsigned long>(s.rxFrames),
                static_cast<unsigned long>(s.rxCrcErrors), static_cast<unsigned long>(s.rxHeaderErrors),
                static_cast<unsigned long>(s.cadRuns), static_cast<unsigned long>(s.cadFree),
                static_cast<unsigned long>(s.cadDetected), static_cast<unsigned long>(s.cadErrors),
                static_cast<unsigned long>(s.busyRxInProgress), static_cast<unsigned long>(s.cadRxFrames),
                static_cast<unsigned long>(s.cadRxTimeouts),
                static_cast<unsigned long>(s.cadRuns ? s.cadTotalUs / s.cadRuns : 0),
                static_cast<unsigned long>(s.cadMaxUs), static_cast<unsigned long>(s.armedExpired),
                static_cast<unsigned long>(s.txStartCallUs), static_cast<unsigned long>(s.txStartCallMaxUs),
                static_cast<unsigned long>(s.txStageUs),
                static_cast<unsigned long>(d.accepted), static_cast<unsigned long>(d.malformed),
                static_cast<unsigned long>(d.duplicates), static_cast<unsigned long>(d.tooOld),
                static_cast<unsigned long>(l.textsQueued), static_cast<unsigned long>(l.textsRejected),
                static_cast<unsigned long>(l.textsSent), static_cast<unsigned long>(l.textsDelivered),
                static_cast<unsigned long>(l.textsFailed), static_cast<unsigned long>(l.textsReceived),
                static_cast<unsigned long>(l.duplicatesSuppressed), static_cast<unsigned long>(l.acksSent),
                static_cast<unsigned long>(l.acksReceived), static_cast<unsigned long>(l.acksUnmatched),
                static_cast<unsigned long>(m.retransmissions), static_cast<unsigned long>(m.ackTimeouts),
                static_cast<unsigned long>(m.retriesExhausted), static_cast<unsigned long>(m.channelBusy),
                static_cast<unsigned long>(m.dutyDeferrals), static_cast<unsigned long>(m.holdsForBetter),
                static_cast<unsigned long>(m.holdsForAck), static_cast<unsigned long>(m.preempted),
                static_cast<unsigned long>(m.expiredByClass[0]), static_cast<unsigned long>(m.expiredByClass[1]),
                static_cast<unsigned long>(m.expiredByClass[2]), static_cast<unsigned long>(m.expiredByClass[3]),
                static_cast<unsigned long>(m.expiredByClass[4]), static_cast<unsigned long>(m.expiredByClass[5]),
                static_cast<unsigned long>(l.pongTimeouts), static_cast<unsigned long>(l.pingsSent),
                static_cast<unsigned long>(l.pongsReceived), static_cast<unsigned long>(duty.usedPpm(now)),
                m.airtimeChargedUs / 1000.0, static_cast<unsigned long>(loopMaxEverUs),
                static_cast<unsigned long>(oledPageMaxUs));
}

void printHeartbeat(uint32_t now) {
  const transport::LoraStats& s = lora.stats();
  const link::RxStats& d = pipeline->stats();
  const link::LinkStats& l = linkManager->stats();
  const link::MacStats& m = linkManager->macStats();
  // Measured duty over min(uptime, Tobs), from actual on-air times. Until a full Tobs has
  // passed this is the rate so far, not a sliding-window figure.
  const uint32_t spanMs = now < rc::DUTY_CYCLE_WINDOW_MS ? now : rc::DUTY_CYCLE_WINDOW_MS;
  const double measuredPct = spanMs ? 100.0 * s.txMeasuredTotalUs / (spanMs * 1000.0) : 0.0;
  ts(now);
  Serial.printf("node %c %08lX | %s | %s | MAC %s q%u | radio %s | noise %.1f dBm | pwr %d dBm | duty limiter %lu ppm,"
                " measured %.3f%% (%lu frames, %.1f ms on air) | loop max %lu us (%lu iters)\n",
                identity.role, static_cast<unsigned long>(identity.nodeId),
                link::linkStateName(peers.overall(now)), link::pingPhaseName(linkManager->phase()),
                link::macStateName(linkManager->mac().state()),
                static_cast<unsigned>(linkManager->mac().queue().size()), lora.opName(),
                static_cast<double>(lora.channelRssiDbm()), apc.currentDbm(),
                static_cast<unsigned long>(duty.usedPpm(now)), measuredPct,
                static_cast<unsigned long>(s.txFrames), s.txMeasuredTotalUs / 1000.0,
                static_cast<unsigned long>(loopMaxUs), static_cast<unsigned long>(loopCount));
  Serial.printf("             radio rx %lu crc %lu hdr %lu | cad %lu free %lu det %lu rxbusy %lu | DL ok %lu bad %lu "
                "dup %lu old %lu | ping tx %lu rx %lu | pong tx %lu rx %lu late %lu | timeouts %lu | "
                "text q %lu dlv %lu fail %lu rx %lu | retx %lu | duty-defer %lu txerr %lu\n",
                static_cast<unsigned long>(s.rxFrames), static_cast<unsigned long>(s.rxCrcErrors),
                static_cast<unsigned long>(s.rxHeaderErrors), static_cast<unsigned long>(s.cadRuns),
                static_cast<unsigned long>(s.cadFree), static_cast<unsigned long>(s.cadDetected),
                static_cast<unsigned long>(s.busyRxInProgress), static_cast<unsigned long>(d.accepted),
                static_cast<unsigned long>(d.malformed), static_cast<unsigned long>(d.duplicates),
                static_cast<unsigned long>(d.tooOld), static_cast<unsigned long>(l.pingsSent),
                static_cast<unsigned long>(l.pingsReceived), static_cast<unsigned long>(l.pongsSent),
                static_cast<unsigned long>(l.pongsReceived), static_cast<unsigned long>(l.pongsLate),
                static_cast<unsigned long>(l.pongTimeouts), static_cast<unsigned long>(l.textsQueued),
                static_cast<unsigned long>(l.textsDelivered), static_cast<unsigned long>(l.textsFailed),
                static_cast<unsigned long>(l.textsReceived), static_cast<unsigned long>(m.retransmissions),
                static_cast<unsigned long>(m.dutyDeferrals), static_cast<unsigned long>(s.txErrors));
  for (link::PeerInfo& p : peers) {
    if (!p.used) continue;
    Serial.printf("             peer %08lX %s heard %lu ms ago | in %.1f/%.1f dB | out %.1f/%.1f dB%s"
                  " | rtt last %lu avg %.1f ms%s | pdr %u%% (%u)\n",
                  static_cast<unsigned long>(p.id),
                  peers.isConnected(p, now) ? "CONNECTED" : "LOST",
                  static_cast<unsigned long>(now - p.lastHeardMs),
                  static_cast<double>(p.inbound.rssiAvgDbm), static_cast<double>(p.inbound.snrAvgDb),
                  static_cast<double>(p.outbound.rssiAvgDbm), static_cast<double>(p.outbound.snrAvgDb),
                  p.outbound.valid ? "" : " (none)", static_cast<unsigned long>(p.rtt.lastMs),
                  static_cast<double>(p.rtt.avgMs), p.rtt.valid ? "" : " (none)", p.pdrPercent(),
                  p.pdrSamples);
  }
  loopMaxUs = 0;
  loopCount = 0;
}

}  // namespace

void setup() {
  Serial.setTxBufferSize(SERIAL_TX_BUFFER);  // must precede begin(); printing then rarely blocks
  Serial.begin(115200);
  delay(1500);  // let the serial monitor attach

  hal::init();
  pinMode(board::PRG_BUTTON, INPUT_PULLUP);  // board has a pull-up too; harmless
  identity = hal::readIdentity();
  static link::ReceivePipeline rxPipeline(identity.nodeId);
  pipeline = &rxPipeline;

  oledOk = display::begin();
  display::selfTest();

  const transport::Status radioStatus = lora.begin();

  static link::LinkManager manager(
      link::LinkConfig{identity.nodeId, rc::PING_INTERVAL_MS, rc::PING_JITTER_MS, lc::PONG_TIMEOUT_MS,
                       lc::PONG_DELAY_MIN_MS, lc::PONG_DELAY_MAX_MS, lc::ACK_TURNAROUND_MS},
      link::defaultMacConfig(identity.nodeId), linkTransport, duty, apc, peers, &hardwareRandom);
  linkManager = &manager;

  view.nodeId = identity.nodeId;
  view.role = identity.role;
  view.rfTxEnabled = rc::RF_TX_ENABLED;

  printBanner(radioStatus);
  if (lora.ready()) linkManager->begin(millis());
  prevStats = linkManager->stats();
#if DRIVELINK_FIELD_TEST
  field_runtime::begin(field_runtime::Context{&identity, &lora, &txGate, pipeline, linkManager, &peers, &apc,
                                              &duty, &oledOk},
                       millis());
#endif
}

void loop() {
  static uint32_t lastRender = 0;
  static uint32_t lastHeartbeat = 0;
  const uint32_t loopStartUs = micros();

  if (lora.ready()) {
    for (int i = 0; i < RX_FRAMES_PER_LOOP && lora.receive(rxFrame); ++i) onFrame(rxFrame);
    linkManager->tick(millis());
  }

  const uint32_t now = millis();
  if (lora.ready()) {
    pollSerial(now);
    pollButton(now);
    logTxEvents();
    logChat(now);
  }
  logLinkEvents(now);
#if DRIVELINK_FIELD_TEST
  field_runtime::poll(now);
#endif
  hal::setLed((now / 500) % 2);

#if DRIVELINK_FIELD_TEST
  const uint32_t refreshMs = field_runtime::displayRefreshMs();  // 10 fps while armed (animation)
#else
  const uint32_t refreshMs = DISPLAY_REFRESH_MS;
#endif
  if (forceRender || now - lastRender >= refreshMs) {
    forceRender = false;
    lastRender = now;
    updateView(now);
#if DRIVELINK_FIELD_TEST
    field_runtime::renderOled(now);  // RAM only
#else
    display::render(view);  // RAM only
#endif
  } else {
    const uint32_t t0 = micros();
    display::pump();
    const uint32_t took = micros() - t0;
    if (took > oledPageMaxUs) oledPageMaxUs = took;
  }

  if (now - lastHeartbeat >= SERIAL_HEARTBEAT_MS) {
    lastHeartbeat = now;
    printHeartbeat(now);
  }

  const uint32_t tookUs = micros() - loopStartUs;
  if (tookUs > loopMaxUs) loopMaxUs = tookUs;
  if (tookUs > loopMaxEverUs && now > 5000) loopMaxEverUs = tookUs;  // ignore boot
  loopCount++;
}
