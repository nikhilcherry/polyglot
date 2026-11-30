#include "app/field_runtime.h"

#if DRIVELINK_FIELD_TEST

#include <Arduino.h>

#include "config/node_roles.h"
#include "config/radio_config.h"
#include "display/oled_ui.h"
#include "field/arm_gesture.h"
#include "field/field_format.h"
#include "field/field_tracker.h"
#include "field/log_ring.h"
#include "link/airtime_budget.h"
#include "protocol/codec.h"

namespace drivelink::field_runtime {

namespace {

namespace fc = field_config;
using field::Maybe;

constexpr size_t FIELD_LINE_MAX = 640;
constexpr size_t MAX_TRACKED_PEERS = 4;
constexpr int MAX_CRC_ROWS_PER_POLL = 4;

// The periodic TEXT (+ the ACK the peer sends back) on top of the nominal PING/PONG plan must still
// fit the enforced duty-cycle limit, with the same TX overhead the limiter charges. Retries are not
// included: the limiter itself defers frames if they ever push the real usage over the limit.
namespace budget = link::airtime_budget;
constexpr uint32_t MSG_TEXT_US =
    transport::loraAirtimeUs(budget::MODULATION, protocol::PACKET_OVERHEAD + fc::MSG_MAX_PAYLOAD_BYTES);
constexpr uint64_t MSG_CHARGED_PPM =
    fc::MSG_INTERVAL_MS == 0
        ? 0
        : static_cast<uint64_t>(MSG_TEXT_US + budget::ACK_US + 2 * radio_config::TX_OVERHEAD_ALLOWANCE_US) *
              1000000ull / (static_cast<uint64_t>(fc::MSG_INTERVAL_MS) * 1000ull);
static_assert(budget::TWO_NODE_CHARGED_WORST_PPM + MSG_CHARGED_PPM <= radio_config::DUTY_CYCLE_ENFORCED_PERMILLE * 1000ull,
              "MSG_INTERVAL_MS too short: PING/PONG + periodic TEXT/ACK would exceed the duty-cycle limit");

struct PeerTrack {
  bool used = false;
  uint32_t id = 0;
  field::SeqTracker seq{fc::SEQ_RESTART_JUMP};
};

Context ctx{};
PeerTrack tracks[MAX_TRACKED_PEERS];
field::ConnectionTracker conn;
uint32_t prevCrc = 0;
uint32_t prevHdr = 0;
uint32_t lastSummaryMs = 0;
link::LinkState prevState = link::LinkState::NoPeers;
bool prevArmed = false;
uint32_t malformedRx = 0;

// Last protocol frame seen in each direction (shown on the OLED), and the periodic TEXT sender.
struct LastFrame {
  bool valid = false;
  const char* type = "";
  uint16_t seq = 0;
  bool hasText = false;
  char text[20] = "";
  char state[6] = "";  // TX of a TEXT: SENT | RTRY | ACK | FAIL
};
LastFrame lastRx;
LastFrame lastTx;

// The TEXT message the armed screen shows: the latest one sent or received since arming.
struct ShownMsg {
  bool valid = false;
  bool outgoing = false;
  char from = '?';
  uint16_t seq = 0;
  char text[48] = "";
  char state[6] = "";  // outgoing: SENT | RTRY | ACK | FAIL
  uint32_t sinceMs = 0;
};
ShownMsg shown;
uint32_t armedAtMs = 0;
bool msgPending = false;   // a periodic TEXT is queued/in flight: wait for its outcome before the next one
bool msgEverQueued = false;
uint32_t msgQueuedAtMs = 0;
uint32_t msgCount = 0;

// RAM log of every FT event (volatile: lost at reset/power-off), and the local arming gesture.
field::LogRow logRows[fc::LOG_ROWS];
field::LogRing ring(logRows, fc::LOG_ROWS);
field::ArmGesture gesture(field::ArmGestureConfig{fc::LOCAL_ARM_LOCKOUT_MS, fc::LOCAL_ARM_HOLD_MS,
                                                  fc::LOCAL_ARM_CONFIRM_MS, fc::LOCAL_ARM_SESSION_MS,
                                                  fc::LOCAL_DISARM_HOLD_MS, fc::LOCAL_CLICK_MAX_MS,
                                                  fc::BUTTON_DEBOUNCE_MS});
uint32_t markCount = 0;
bool buttonMsgEver = false;      // a PRG click already sent a message
uint32_t lastButtonMsgMs = 0;
char noticeText[28] = "";
uint32_t noticeUntilMs = 0;

// /dump state: the log is streamed a few rows per loop pass so the radio loop never blocks.
bool dumpActive = false;
size_t dumpNext = 0;
size_t dumpRows = 0;
bool dumpHeaderSent = false;
uint32_t dumpSkipped = 0;

void emit(const char* line) { Serial.println(line); }

void emitEvent(const field::PktEvent& e) {
  if (dumpActive) {  // the ring is frozen while it is exported; live rows would be mixed into the dump
    dumpSkipped++;
    return;
  }
  char buf[FIELD_LINE_MAX];
  field::formatEvent(buf, sizeof(buf), e);
  emit(buf);
  ring.push(e);
}

void setNotice(uint32_t now, const char* text) {
  snprintf(noticeText, sizeof(noticeText), "%s", text);
  noticeUntilMs = now + 3000;
}

void formatFrameLine(char* out, size_t n, const char* dir, const LastFrame& f) {
  if (!f.valid) {
    out[0] = '\0';
    return;
  }
  int w = snprintf(out, n, "%s %s #%u", dir, f.type, static_cast<unsigned>(f.seq));
  if (f.hasText && w > 0 && static_cast<size_t>(w) < n) w += snprintf(out + w, n - w, " %s", f.text);
  if (f.state[0] != '\0' && w > 0 && static_cast<size_t>(w) < n) snprintf(out + w, n - w, " %s", f.state);
}

// Queues the next periodic TEXT: only while armed and CONNECTED, one at a time, so a dead link never
// piles up retries and the airtime stays inside the budget checked above.
void pollMessages(uint32_t nowMs) {
  if (fc::MSG_INTERVAL_MS == 0) return;
  if (msgPending && nowMs - msgQueuedAtMs >= fc::MSG_PENDING_TIMEOUT_MS) msgPending = false;  // outcome lost
  if (msgPending || !ctx.gate->armed()) return;
  if (ctx.peers->overall(nowMs) != link::LinkState::Connected) return;
  if (msgEverQueued && nowMs - msgQueuedAtMs < fc::MSG_INTERVAL_MS) return;
  char text[fc::MSG_MAX_PAYLOAD_BYTES + 1];
  const int len = snprintf(text, sizeof(text), "%c n%lu u%lus", ctx.identity->role,
                           static_cast<unsigned long>(msgCount + 1), static_cast<unsigned long>(nowMs / 1000));
  if (len <= 0) return;
  const size_t n = static_cast<size_t>(len) < sizeof(text) ? static_cast<size_t>(len) : sizeof(text) - 1;
  const link::SubmitResult r = ctx.linkManager->sendText(text, n, nowMs);
  msgEverQueued = true;
  msgQueuedAtMs = nowMs;  // queue full: try again after the interval
  if (r == link::SubmitResult::Queued) {
    msgCount++;
    msgPending = true;
  }
}

PeerTrack* trackFor(uint32_t id) {
  PeerTrack* freeSlot = nullptr;
  for (PeerTrack& t : tracks) {
    if (t.used && t.id == id) return &t;
    if (!t.used && freeSlot == nullptr) freeSlot = &t;
  }
  if (freeSlot == nullptr) return nullptr;
  freeSlot->used = true;
  freeSlot->id = id;
  return freeSlot;
}

const char* stateName(link::LinkState s) {
  switch (s) {
    case link::LinkState::NoPeers:   return "NOPEERS";
    case link::LinkState::Connected: return "CONNECTED";
    case link::LinkState::Lost:      return "LOST";
  }
  return "?";
}

field::Quality currentQuality(const link::PeerInfo* p, bool connected, const PeerTrack* t) {
  field::QualityInput in;
  in.connected = connected;
  if (p != nullptr) {
    // Worst direction: the weaker of how we hear the peer and how it hears us.
    bool have = false;
    float margin = 0.0f;
    if (p->inbound.valid) {
      margin = ctx.apc->marginDb(p->inbound.rssiAvgDbm, p->inbound.snrAvgDb);
      have = true;
    }
    if (p->outbound.valid) {
      const float m = ctx.apc->marginDb(p->outbound.rssiAvgDbm, p->outbound.snrAvgDb);
      margin = have ? (m < margin ? m : margin) : m;
      have = true;
    }
    in.hasMargin = have;
    in.marginDb = margin;
    if (p->pdrSamples > 0) {
      in.hasPdr = true;
      in.pdrPercent = p->pdrPercent();
    }
  }
  if (!in.hasPdr && t != nullptr && t->seq.hasDeliveryPercent()) {
    in.hasPdr = true;
    in.pdrPercent = static_cast<uint8_t>(t->seq.deliveryPercent() + 0.5f);
  }
  return field::estimateQuality(in);
}

void renderArmedScreen(uint32_t nowMs) {
  const link::PeerInfo* p = ctx.peers->mostRecent();
  const PeerTrack* t = p != nullptr ? trackFor(p->id) : nullptr;
  const link::LinkState state = ctx.peers->overall(nowMs);
  const bool connected = state == link::LinkState::Connected;

  field::ArmedView v;
  v.role = ctx.identity->role;
  v.link = !ctx.lora->ready() ? "FAULT"
           : state == link::LinkState::NoPeers ? "LISTENING"
           : connected ? "CONNECTED" : "LOST";
  v.connected = connected;
  v.quality = currentQuality(p, connected, t);
  if (fc::LOCAL_ARM && gesture.localSession()) {
    v.hasSession = true;
    v.sessionRemainingS = gesture.sessionRemainingMs(nowMs) / 1000;
  }
  v.nowMs = nowMs;
  v.armedForMs = nowMs - armedAtMs;
  if (shown.valid) {
    v.hasMsg = true;
    v.outgoing = shown.outgoing;
    v.from = shown.from;
    v.seq = shown.seq;
    snprintf(v.text, sizeof(v.text), "%s", shown.text);
    v.state = shown.state;
    v.msgAgeMs = static_cast<int32_t>(nowMs - shown.sinceMs) > 0 ? nowMs - shown.sinceMs : 0;
  }
  if (p != nullptr && p->inbound.valid) v.rssiDbm = static_cast<int>(p->inbound.rssiLastDbm);
  v.tx = ctx.lora->stats().txFrames;
  v.rx = ctx.pipeline->stats().accepted;
  if (static_cast<int32_t>(nowMs - noticeUntilMs) < 0) v.notice = noticeText;
  display::renderArmed(v);
}

void printInfo() {
  char buf[FIELD_LINE_MAX];
  field::Info i;
  i.nodeId = ctx.identity->nodeId;
  i.role = ctx.identity->role;
  i.armed = ctx.gate->armed();
  i.radioReady = ctx.lora->ready();
  i.oledOk = *ctx.oledOk;
  field::formatInfo(buf, sizeof(buf), i);
  emit(buf);
}

void printSummary(uint32_t now) {
  const link::PeerInfo* p = ctx.peers->mostRecent();
  const bool connected = ctx.peers->overall(now) == link::LinkState::Connected;
  const PeerTrack* t = p != nullptr ? trackFor(p->id) : nullptr;
  const transport::LoraStats& ls = ctx.lora->stats();
  const link::RxStats& rs = ctx.pipeline->stats();

  field::Summary s;
  s.atMs = now;
  s.nodeId = ctx.identity->nodeId;
  if (p != nullptr) s.peerId = p->id;
  s.state = stateName(ctx.peers->overall(now));
  s.quality = currentQuality(p, connected, t);
  s.armed = ctx.gate->armed();
  s.txFrames = ls.txFrames;
  s.rxOk = rs.accepted;
  s.rxCrc = ls.rxCrcErrors;
  s.rxHdr = ls.rxHeaderErrors;
  s.rxMalformed = rs.malformed;
  s.rxDup = rs.duplicates + rs.tooOld;
  if (t != nullptr) {
    s.rxMissing = t->seq.missing();
    if (t->seq.hasDeliveryPercent()) s.rxDeliveryPct = t->seq.deliveryPercent();
  }
  if (p != nullptr) {
    if (p->pingsExpected > 0) s.pingPdrPct = static_cast<uint8_t>(100u * p->pongsMatched / p->pingsExpected);
    s.pingN = p->pingsExpected;
    if (p->inbound.valid) {
      s.rssiIn = p->inbound.rssiAvgDbm;
      s.snrIn = p->inbound.snrAvgDb;
    }
    if (p->outbound.valid) {
      s.rssiOut = p->outbound.rssiAvgDbm;
      s.snrOut = p->outbound.snrAvgDb;
    }
  }
  s.txDbm = ctx.apc->currentDbm();
  s.airTotalMs = static_cast<float>(ls.txMeasuredTotalUs) / 1000.0f;
  s.dutyPpm = ctx.duty->usedPpm(now);
  s.noiseDbm = ctx.lora->channelRssiDbm();
  s.lossEvents = conn.lossEvents();
  s.reconnects = conn.reconnects();
  s.outageMs = conn.totalOutageMs(now);
  s.gateBlocked = ctx.gate->blockedCount();

  char buf[FIELD_LINE_MAX];
  field::formatSummary(buf, sizeof(buf), s);
  emit(buf);
}

void emitState(uint32_t now, const char* kind, const char* status) {
  field::PktEvent e;
  e.atMs = now;
  e.nodeId = ctx.identity->nodeId;
  e.kind = kind;
  e.status = status;
  const link::PeerInfo* p = ctx.peers->mostRecent();
  if (p != nullptr) e.peerId = p->id;
  emitEvent(e);
}

void startDump() {
  if (ctx.gate->armed()) {
    emit("FD error=armed (disarm first: exporting would stall measurements)");
    return;
  }
  dumpActive = true;
  dumpNext = 0;
  dumpRows = ring.size();
  dumpHeaderSent = false;
  dumpSkipped = 0;
}

// Streams a few lines per call, only while the serial buffer has room (never blocks the loop).
void pumpDump(uint32_t nowMs) {
  if (!dumpActive) return;
  if (ctx.gate->armed()) {  // armed meanwhile: stop at once, keep the radio loop responsive
    emit("FD end aborted=armed");
    dumpActive = false;
    return;
  }
  char buf[FIELD_LINE_MAX];
  for (int budget = 8; budget > 0 && Serial.availableForWrite() > 200; --budget) {
    if (!dumpHeaderSent) {
      field::formatDumpBegin(buf, sizeof(buf), ctx.identity->nodeId, ring, nowMs);
      emit(buf);
      dumpHeaderSent = true;
    } else if (dumpNext < dumpRows) {
      field::PktEvent e;
      if (ring.get(dumpNext, ctx.identity->nodeId, e)) {
        field::formatEvent(buf, sizeof(buf), e);
        emit(buf);
      }
      dumpNext++;
    } else {
      field::formatDumpEnd(buf, sizeof(buf), dumpRows, dumpSkipped);
      emit(buf);
      dumpActive = false;
      return;
    }
  }
}

}  // namespace

void begin(const Context& c, uint32_t nowMs) {
  ctx = c;
  char head[FIELD_LINE_MAX];
  field::formatFtHeader(head, sizeof(head));
  emit(head);
  if (fc::AUTOARM) ctx.gate->arm();
  prevArmed = ctx.gate->armed();
  armedAtMs = nowMs;
  display::setContrast(fc::OLED_CONTRAST);
  printInfo();
  emitState(nowMs, "STATE", prevArmed ? "ARMED" : "DISARMED");
}

void onFrame(const transport::RxFrame& frame, const protocol::Packet& pkt, const link::RxResult& result,
             bool rttSampleAdded, uint32_t rttMs, uint32_t nowMs) {
  (void)nowMs;
  field::PktEvent e;
  e.atMs = frame.receivedAtMs;
  e.nodeId = ctx.identity->nodeId;
  e.dir = "RX";
  if (frame.quality.valid) {
    e.rssiDbm = frame.quality.rssiDbm;
    e.snrDb = frame.quality.snrDb;
  }
  char status[48];
  switch (result.outcome) {
    case link::RxOutcome::Accepted: {
      e.peerId = pkt.header.senderId;
      e.type = protocol::messageTypeName(pkt.header.type);
      e.seq = pkt.header.seq;
      e.status = result.seqVerdict == link::SeqVerdict::SenderRestarted ? "OK_PEER_RESTART" : "OK";
      lastRx = LastFrame{};
      lastRx.valid = true;
      lastRx.type = e.type;
      lastRx.seq = pkt.header.seq;
      if (pkt.header.type == protocol::MessageType::Text) {
        const link::TextEvent& te = ctx.linkManager->lastText();  // onPacket() already stored this message
        if (te.valid && !te.outgoing) {
          lastRx.hasText = true;
          snprintf(lastRx.text, sizeof(lastRx.text), "%.19s", te.text);
          shown = ShownMsg{};
          shown.valid = true;
          shown.from = node_roles::roleFor(pkt.header.senderId);
          shown.seq = pkt.header.seq;
          snprintf(shown.text, sizeof(shown.text), "%s", te.text);
          shown.sinceMs = frame.receivedAtMs;
        }
      }
      if (pkt.header.type == protocol::MessageType::Pong && rttSampleAdded) e.latencyMs = rttMs;
      PeerTrack* t = trackFor(pkt.header.senderId);
      if (t != nullptr) t->seq.onAccepted(pkt.header.seq);
      break;
    }
    case link::RxOutcome::Rejected: {
      e.peerId = pkt.header.senderId;
      e.type = protocol::messageTypeName(pkt.header.type);
      e.seq = pkt.header.seq;
      const bool dup = result.seqVerdict == link::SeqVerdict::Duplicate;
      e.status = dup ? "DUP" : "TOO_OLD";
      PeerTrack* t = trackFor(pkt.header.senderId);
      if (t != nullptr) t->seq.onDuplicate();
      break;
    }
    case link::RxOutcome::OwnPacket:
      e.status = "OWN";
      break;
    case link::RxOutcome::Malformed:
    default:
      malformedRx++;
      snprintf(status, sizeof(status), "MALFORMED:%s", protocol::decodeResultName(result.decodeResult));
      e.status = status;
      break;
  }
  emitEvent(e);
}

void onTxEvent(const link::TxEvent& ev, uint32_t measuredAirUs) {
  field::PktEvent e;
  e.atMs = ev.atMs;
  e.nodeId = ctx.identity->nodeId;
  e.dir = "TX";
  e.type = protocol::messageTypeName(ev.type);
  e.seq = ev.seq;
  char status[40];
  switch (ev.kind) {
    case link::TxEvent::Kind::Transmitted:
      e.txDbm = ev.powerDbm;
      e.airMeasUs = measuredAirUs;
      e.airCalcUs = field::calcAirtimeUs(ev.type, ev.payloadLength);
      e.status = ev.attempts > 1 ? "RETRY" : "TX";
      lastTx = LastFrame{};
      lastTx.valid = true;
      lastTx.type = e.type;
      lastTx.seq = ev.seq;
      if (ev.type == protocol::MessageType::Text) {
        lastTx.hasText = true;
        snprintf(lastTx.text, sizeof(lastTx.text), "%.19s", ev.text);
        snprintf(lastTx.state, sizeof(lastTx.state), "%s", ev.attempts > 1 ? "RTRY" : "SENT");
        if (ev.attempts <= 1 || !(shown.valid && shown.outgoing && shown.seq == ev.seq)) {  // a retry is not news
          shown = ShownMsg{};
          shown.valid = true;
          shown.outgoing = true;
          shown.from = ctx.identity->role;
          shown.seq = ev.seq;
          snprintf(shown.text, sizeof(shown.text), "%s", ev.text);
          shown.sinceMs = ev.atMs;
        }
        snprintf(shown.state, sizeof(shown.state), "%s", ev.attempts > 1 ? "RTRY" : "SENT");
      }
      break;
    case link::TxEvent::Kind::Delivered:
      e.latencyMs = ev.sinceFirstTxMs;
      e.status = "DELIVERED";
      if (ev.type == protocol::MessageType::Text) {
        msgPending = false;
        if (lastTx.valid && lastTx.hasText && lastTx.seq == ev.seq) snprintf(lastTx.state, sizeof(lastTx.state), "ACK");
        if (shown.valid && shown.outgoing && shown.seq == ev.seq) snprintf(shown.state, sizeof(shown.state), "ACK");
      }
      break;
    case link::TxEvent::Kind::Dropped:
      if (ev.type == protocol::MessageType::Text) {
        msgPending = false;
        if (lastTx.valid && lastTx.hasText && lastTx.seq == ev.seq) snprintf(lastTx.state, sizeof(lastTx.state), "FAIL");
        if (shown.valid && shown.outgoing && shown.seq == ev.seq) snprintf(shown.state, sizeof(shown.state), "FAIL");
      }
      if (ev.reason == link::DropReason::TxRefused && !ctx.gate->armed()) {
        e.status = "GATED";  // refused because the board is disarmed, nothing was transmitted
      } else {
        snprintf(status, sizeof(status), "DROPPED:%s", link::dropReasonName(ev.reason));
        e.status = status;
      }
      break;
  }
  emitEvent(e);
}

void poll(uint32_t nowMs) {
  // LoRa CRC / header failures never reach the pipeline: log them from the radio counters.
  const transport::LoraStats& ls = ctx.lora->stats();
  int rows = 0;
  while (prevCrc < ls.rxCrcErrors && rows < MAX_CRC_ROWS_PER_POLL) {
    field::PktEvent e;
    e.atMs = nowMs;
    e.nodeId = ctx.identity->nodeId;
    e.dir = "RX";
    e.status = "CRC_ERR";
    emitEvent(e);
    prevCrc++;
    rows++;
  }
  if (prevCrc < ls.rxCrcErrors && rows >= MAX_CRC_ROWS_PER_POLL) prevCrc = ls.rxCrcErrors;  // burst: counted in FS
  while (prevHdr < ls.rxHeaderErrors && rows < MAX_CRC_ROWS_PER_POLL) {
    field::PktEvent e;
    e.atMs = nowMs;
    e.nodeId = ctx.identity->nodeId;
    e.dir = "RX";
    e.status = "HDR_ERR";
    emitEvent(e);
    prevHdr++;
    rows++;
  }
  if (prevHdr < ls.rxHeaderErrors) prevHdr = ls.rxHeaderErrors;

  const link::LinkState state = ctx.peers->overall(nowMs);
  conn.update(state == link::LinkState::Connected, nowMs);
  if (state != prevState) {
    emitState(nowMs, "LINK", stateName(state));
    prevState = state;
  }
  if (ctx.gate->armed() != prevArmed) {
    prevArmed = ctx.gate->armed();
    emitState(nowMs, "STATE", prevArmed ? "ARMED" : "DISARMED");
    if (prevArmed) {  // fresh session: intro animation, no old message
      armedAtMs = nowMs;
      shown = ShownMsg{};
    }
  }
  pumpDump(nowMs);
  pollMessages(nowMs);
  if (nowMs - lastSummaryMs >= fc::SUMMARY_INTERVAL_MS) {
    lastSummaryMs = nowMs;
    printSummary(nowMs);
  }
}

bool handleCommand(const char* line, uint32_t nowMs) {
  char buf[128];
  if (strcmp(line, "/info") == 0) {
    char head[FIELD_LINE_MAX];
    field::formatFtHeader(head, sizeof(head));
    emit(head);
    printInfo();
    return true;
  }
  if (strcmp(line, "/arm") == 0) {
    const bool ok = ctx.lora->ready();
    if (ok) {
      ctx.gate->arm();
      gesture.externalArm(nowMs);
    }
    snprintf(buf, sizeof(buf), "FC cmd=arm result=%s armed=%d", ok ? "ok" : "radio_not_ready", ctx.gate->armed() ? 1 : 0);
    emit(buf);
    return true;
  }
  if (strcmp(line, "/disarm") == 0) {
    ctx.gate->disarm();
    gesture.externalDisarm();
    snprintf(buf, sizeof(buf), "FC cmd=disarm result=ok armed=%d", ctx.gate->armed() ? 1 : 0);
    emit(buf);
    return true;
  }
  if (strcmp(line, "/field") == 0) {
    printSummary(nowMs);
    return true;
  }
  if (strcmp(line, "/log") == 0) {
    snprintf(buf, sizeof(buf), "FD status storage=RAM persisted=0 rows=%u capacity=%u overwritten=%lu total=%lu",
             static_cast<unsigned>(ring.size()), static_cast<unsigned>(ring.capacity()),
             static_cast<unsigned long>(ring.overwritten()), static_cast<unsigned long>(ring.totalPushed()));
    emit(buf);
    return true;
  }
  if (strcmp(line, "/dump") == 0) {
    startDump();
    return true;
  }
  return false;
}

void pollButton(bool pressed, uint32_t nowMs) {
  if (!fc::LOCAL_ARM) return;  // PRG is inert unless local arming was compiled in on purpose
  const field::ArmAction a = gesture.update(pressed, nowMs);
  switch (a) {
    case field::ArmAction::None:
      break;
    case field::ArmAction::ShowConfirm:
      emitState(nowMs, "STATE", field::armActionName(a));
      break;
    case field::ArmAction::Arm:
      if (ctx.lora->ready()) {
        ctx.gate->arm();
        emitState(nowMs, "STATE", field::armActionName(a));
        setNotice(nowMs, "ARMED: radio ON");
      } else {
        gesture.externalDisarm();
        emitState(nowMs, "STATE", "ARM_REFUSED_RADIO_NOT_READY");
        setNotice(nowMs, "RADIO NOT READY");
      }
      break;
    case field::ArmAction::ConfirmTimeout:
      emitState(nowMs, "STATE", field::armActionName(a));
      setNotice(nowMs, "ARM TIMEOUT: silent");
      break;
    case field::ArmAction::ConfirmCancel:
      emitState(nowMs, "STATE", field::armActionName(a));
      setNotice(nowMs, "ARM CANCELLED");
      break;
    case field::ArmAction::DisarmHold:
    case field::ArmAction::DisarmTimeout:
      ctx.gate->disarm();
      emitState(nowMs, "STATE", field::armActionName(a));
      setNotice(nowMs, a == field::ArmAction::DisarmHold ? "DISARMED: radio OFF" : "SESSION END: radio OFF");
      break;
    case field::ArmAction::Mark: {
      markCount++;
      field::PktEvent e;
      e.atMs = nowMs;
      e.nodeId = ctx.identity->nodeId;
      e.kind = "STATE";
      e.status = "MARK";
      e.seq = static_cast<uint16_t>(markCount);  // for MARK rows `seq` is the checkpoint number
      emitEvent(e);
      // The click also sends "HELLO FROM <role>" (reliable TEXT). The big screen shows it sliding out and
      // the footer shows SENT -> ACK, so no notice unless it could not be sent.
      if (buttonMsgEver && nowMs - lastButtonMsgMs < fc::BUTTON_MSG_COOLDOWN_MS) {
        setNotice(nowMs, "WAIT: too soon");
        break;
      }
      char text[fc::MSG_MAX_PAYLOAD_BYTES + 1];
      const int len = snprintf(text, sizeof(text), "HELLO FROM %c", ctx.identity->role);
      const size_t n = len > 0 && static_cast<size_t>(len) < sizeof(text) ? static_cast<size_t>(len) : sizeof(text) - 1;
      const link::SubmitResult r = ctx.linkManager->sendText(text, n, nowMs);
      buttonMsgEver = true;
      lastButtonMsgMs = nowMs;
      if (r != link::SubmitResult::Queued) setNotice(nowMs, "QUEUE FULL");
      break;
    }
  }
}

uint32_t displayRefreshMs() {
  return (ctx.gate != nullptr && ctx.gate->armed()) ? fc::ARMED_REFRESH_MS : fc::IDLE_REFRESH_MS;
}

void renderOled(uint32_t nowMs) {
  if (ctx.gate->armed()) {
    renderArmedScreen(nowMs);
    return;
  }
  const link::PeerInfo* p = ctx.peers->mostRecent();
  const PeerTrack* t = p != nullptr ? trackFor(p->id) : nullptr;
  const link::LinkState state = ctx.peers->overall(nowMs);
  const bool connected = state == link::LinkState::Connected;

  field::FieldView v;
  v.role = ctx.identity->role;
  v.nodeId = ctx.identity->nodeId;
  v.armed = ctx.gate->armed();
  v.mode = v.armed ? "ARMED" : "STBY";
  char notice[40] = "";
  if (fc::LOCAL_ARM) {
    switch (gesture.state()) {
      case field::ArmState::Holding:
        v.mode = "HOLD";
        snprintf(notice, sizeof(notice), "KEEP HOLDING TO ARM...");
        break;
      case field::ArmState::ConfirmWaitRelease:
        v.mode = "ARM?";
        snprintf(notice, sizeof(notice), "RELEASE, THEN CLICK %lus",
                 static_cast<unsigned long>(gesture.confirmRemainingMs(nowMs) / 1000 + 1));
        break;
      case field::ArmState::Confirm:
        v.mode = "ARM?";
        snprintf(notice, sizeof(notice), "CLICK = ARM RADIO  %lus",
                 static_cast<unsigned long>(gesture.confirmRemainingMs(nowMs) / 1000 + 1));
        break;
      default:
        break;
    }
    if (gesture.localSession()) {
      v.hasSession = true;
      v.sessionRemainingS = gesture.sessionRemainingMs(nowMs) / 1000;
    }
  }
  if (notice[0] != '\0') v.notice = notice;
  else if (static_cast<int32_t>(nowMs - noticeUntilMs) < 0) v.notice = noticeText;
  char rxLine[48];
  char txLine[48];
  formatFrameLine(rxLine, sizeof(rxLine), "RX", lastRx);
  formatFrameLine(txLine, sizeof(txLine), "TX", lastTx);
  v.rxLine = rxLine;
  v.txLine = txLine;

  v.state = !ctx.lora->ready() ? "RADIO FAULT"
            : state == link::LinkState::NoPeers ? "LISTENING"
            : state == link::LinkState::Connected ? "CONNECTED" : "LOST";
  v.txDbm = ctx.apc->currentDbm();
  v.tx = ctx.lora->stats().txFrames;
  v.rx = ctx.pipeline->stats().accepted;
  v.dutyPpm = ctx.duty->usedPpm(nowMs);
  v.reconnects = conn.reconnects();
  v.logRows = static_cast<uint32_t>(ring.size());
  v.uptimeS = nowMs / 1000;
  if (p != nullptr) {
    v.hasPeer = true;
    v.peerId = p->id;
    if (p->inbound.valid) {
      v.rssiDbm = static_cast<int>(p->inbound.rssiLastDbm);
      v.snrDb = p->inbound.snrLastDb;
      v.ageS = (nowMs - p->inbound.updatedAtMs) / 1000;
      v.stale = !connected;
    }
    if (p->outbound.valid) {
      v.outRssiDbm = static_cast<int>(p->outbound.rssiLastDbm);
      v.outSnrDb = p->outbound.snrLastDb;
    }
  }
  if (t != nullptr) {
    v.lost = t->seq.missing();
    if (t->seq.hasDeliveryPercent()) v.pdrPct = static_cast<uint8_t>(t->seq.deliveryPercent() + 0.5f);
  }
  v.quality = currentQuality(p, connected, t);

  field::FieldLines lines;
  field::formatFieldLines(v, lines);
  display::renderField(lines);
}

}  // namespace drivelink::field_runtime

#endif  // DRIVELINK_FIELD_TEST
