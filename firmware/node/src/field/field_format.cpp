#include "field/field_format.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "config/field_config.h"
#include "config/radio_config.h"
#include "drivelink_version.h"
#include "protocol/ack_payload.h"
#include "protocol/codec.h"
#include "protocol/diag_payload.h"
#include "transport/lora_modulation.h"

namespace drivelink::field {

namespace rc = radio_config;

const char* const FT_COLUMNS =
    "board_ms,node,peer,kind,type,seq,dir,rssi_dbm,snr_db,tx_dbm,air_meas_us,air_calc_us,lat_ms,status";

namespace {

// Bounded appender: never writes past the buffer, always NUL-terminated.
class Out {
 public:
  Out(char* buf, size_t n) : buf_(buf), n_(n) {
    if (n_ > 0) buf_[0] = '\0';
  }
  __attribute__((format(printf, 2, 3))) void put(const char* fmt, ...) {
    if (n_ == 0 || len_ >= n_ - 1) return;
    va_list ap;
    va_start(ap, fmt);
    const int w = vsnprintf(buf_ + len_, n_ - len_, fmt, ap);
    va_end(ap);
    if (w < 0) return;
    len_ = (static_cast<size_t>(w) >= n_ - len_) ? n_ - 1 : len_ + static_cast<size_t>(w);
  }
  size_t length() const { return len_; }

 private:
  char* buf_;
  size_t n_;
  size_t len_ = 0;
};

void csvStr(Out& o, const char* s) { o.put(",%s", s ? s : ""); }
void csvU(Out& o, const Maybe<uint32_t>& m) {
  if (m.has) o.put(",%lu", static_cast<unsigned long>(m.value));
  else o.put(",");
}
void csvF(Out& o, const Maybe<float>& m, int prec) {
  if (m.has) o.put(",%.*f", prec, static_cast<double>(m.value));
  else o.put(",");
}
void kvF(Out& o, const char* key, const Maybe<float>& m, int prec) {
  if (m.has) o.put(" %s=%.*f", key, prec, static_cast<double>(m.value));
  else o.put(" %s=", key);
}

}  // namespace

size_t formatFtHeader(char* buf, size_t n) {
  Out o(buf, n);
  o.put("FH,%s", FT_COLUMNS);
  return o.length();
}

size_t formatEvent(char* buf, size_t n, const PktEvent& e) {
  Out o(buf, n);
  o.put("FT,%lu,%08lX", static_cast<unsigned long>(e.atMs), static_cast<unsigned long>(e.nodeId));
  if (e.peerId.has) o.put(",%08lX", static_cast<unsigned long>(e.peerId.value));
  else o.put(",");
  csvStr(o, e.kind);
  csvStr(o, e.type);
  if (e.seq.has) o.put(",%u", e.seq.value);
  else o.put(",");
  csvStr(o, e.dir);
  csvF(o, e.rssiDbm, 1);
  csvF(o, e.snrDb, 2);
  if (e.txDbm.has) o.put(",%d", e.txDbm.value);
  else o.put(",");
  csvU(o, e.airMeasUs);
  csvU(o, e.airCalcUs);
  csvU(o, e.latencyMs);
  csvStr(o, e.status);
  return o.length();
}

uint32_t frameBytes(protocol::MessageType type, size_t payloadLength) {
  using protocol::MessageType;
  switch (type) {
    case MessageType::Ping: return protocol::PACKET_OVERHEAD + protocol::PING_PAYLOAD_SIZE;
    case MessageType::Pong: return protocol::PACKET_OVERHEAD + protocol::PONG_PAYLOAD_SIZE;
    case MessageType::Ack:  return protocol::PACKET_OVERHEAD + protocol::ACK_PAYLOAD_SIZE;
    case MessageType::Polyglot:
    case MessageType::Text:
      return protocol::PACKET_OVERHEAD + (payloadLength > protocol::MAX_PAYLOAD ? protocol::MAX_PAYLOAD : payloadLength);
  }
  return 0;
}

uint32_t calcAirtimeUs(protocol::MessageType type, size_t payloadLength) {
  return transport::loraAirtimeUs(transport::CONFIGURED_MODULATION, frameBytes(type, payloadLength));
}

size_t formatSummary(char* buf, size_t n, const Summary& s) {
  Out o(buf, n);
  o.put("FS ms=%lu node=%08lX", static_cast<unsigned long>(s.atMs), static_cast<unsigned long>(s.nodeId));
  if (s.peerId.has) o.put(" peer=%08lX", static_cast<unsigned long>(s.peerId.value));
  else o.put(" peer=");
  o.put(" state=%s quality=%s armed=%d tx=%lu rx_ok=%lu rx_crc=%lu rx_hdr=%lu rx_bad=%lu rx_dup=%lu "
        "rx_missing=%lu",
        s.state, qualityName(s.quality), s.armed ? 1 : 0, static_cast<unsigned long>(s.txFrames),
        static_cast<unsigned long>(s.rxOk), static_cast<unsigned long>(s.rxCrc),
        static_cast<unsigned long>(s.rxHdr), static_cast<unsigned long>(s.rxMalformed),
        static_cast<unsigned long>(s.rxDup), static_cast<unsigned long>(s.rxMissing));
  kvF(o, "rx_delivery_pct", s.rxDeliveryPct, 1);
  if (s.pingPdrPct.has) o.put(" ping_pdr_pct=%u", s.pingPdrPct.value);
  else o.put(" ping_pdr_pct=");
  o.put(" ping_n=%lu", static_cast<unsigned long>(s.pingN));
  kvF(o, "rssi_in", s.rssiIn, 1);
  kvF(o, "snr_in", s.snrIn, 2);
  kvF(o, "rssi_out", s.rssiOut, 1);
  kvF(o, "snr_out", s.snrOut, 2);
  o.put(" tx_dbm=%d air_total_ms=%.1f duty_ppm=%lu", s.txDbm, static_cast<double>(s.airTotalMs),
        static_cast<unsigned long>(s.dutyPpm));
  kvF(o, "noise_dbm", s.noiseDbm, 1);
  o.put(" loss_events=%lu reconnects=%lu outage_ms=%lu gate_blocked=%lu",
        static_cast<unsigned long>(s.lossEvents), static_cast<unsigned long>(s.reconnects),
        static_cast<unsigned long>(s.outageMs), static_cast<unsigned long>(s.gateBlocked));
  return o.length();
}

size_t formatInfo(char* buf, size_t n, const Info& i) {
  Out o(buf, n);
  o.put("FI fw=%s proto=0x%02X field=%s node=%08lX role=%c armed=%d radio=%d oled=%d", DRIVELINK_VERSION,
        PROTOCOL_VERSION, field_config::FIELD_TAG, static_cast<unsigned long>(i.nodeId), i.role,
        i.armed ? 1 : 0, i.radioReady ? 1 : 0, i.oledOk ? 1 : 0);
  o.put(" local_arm=%d autoarm=%d session_ms=%lu log=RAM log_rows=%u", field_config::LOCAL_ARM ? 1 : 0,
        field_config::AUTOARM ? 1 : 0, static_cast<unsigned long>(field_config::LOCAL_ARM_SESSION_MS),
        static_cast<unsigned>(field_config::LOG_ROWS));
  o.put(" freq_mhz=%.3f bw_khz=%.1f sf=%u cr=%u preamble=%u crc=%d sync=0x%02X", static_cast<double>(rc::FREQUENCY_MHZ),
        static_cast<double>(rc::BANDWIDTH_KHZ), rc::SPREADING_FACTOR, rc::CODING_RATE_DENOM,
        rc::PREAMBLE_SYMBOLS, rc::LORA_CRC_ON ? 1 : 0, rc::SYNC_WORD);
  o.put(" tx_min=%d tx_max=%d tx_init=%d tx_ceiling=%d approved=%d tx_enabled=%d", rc::TX_POWER_MIN_DBM,
        rc::TX_POWER_MAX_DBM, rc::TX_POWER_INITIAL_DBM, rc::PROTOTYPE_TX_POWER_CEILING_DBM,
        rc::SETTINGS_APPROVED ? 1 : 0, rc::RF_TX_ENABLED ? 1 : 0);
  o.put(" duty_enf_permille=%u duty_reg_permille=%u window_ms=%lu max_packet=%u ping_ms=%lu jitter_ms=%lu",
        rc::DUTY_CYCLE_ENFORCED_PERMILLE, rc::DUTY_CYCLE_REGULATORY_PERMILLE,
        static_cast<unsigned long>(rc::DUTY_CYCLE_WINDOW_MS), static_cast<unsigned>(protocol::MAX_PACKET_SIZE),
        static_cast<unsigned long>(rc::PING_INTERVAL_MS), static_cast<unsigned long>(rc::PING_JITTER_MS));
  return o.length();
}

static const char* qualityShort(Quality q) {
  switch (q) {
    case Quality::Excellent: return "EXCL";
    case Quality::Good:      return "GOOD";
    case Quality::Marginal:  return "MARG";
    case Quality::Poor:      return "POOR";
    case Quality::None:      return "----";
  }
  return "?";
}

void formatFieldLines(const FieldView& v, FieldLines& out) {
  snprintf(out.headerLeft, sizeof(out.headerLeft), "v%s %c %08lX", DRIVELINK_VERSION, v.role,
           static_cast<unsigned long>(v.nodeId));
  if (v.hasSession) {
    snprintf(out.headerRight, sizeof(out.headerRight), "ARM %02lu:%02lu",
             static_cast<unsigned long>(v.sessionRemainingS / 60), static_cast<unsigned long>(v.sessionRemainingS % 60));
  } else {
    snprintf(out.headerRight, sizeof(out.headerRight), "%s", v.mode);
  }

  if (v.hasPeer) {
    snprintf(out.peerLeft, sizeof(out.peerLeft), "PEER %08lX", static_cast<unsigned long>(v.peerId));
  } else {
    snprintf(out.peerLeft, sizeof(out.peerLeft), "PEER -");
  }
  snprintf(out.peerRight, sizeof(out.peerRight), "%s", v.state);

  char rssi[10] = "--";
  char snr[10] = "--";
  if (v.rssiDbm.has) snprintf(rssi, sizeof(rssi), "%d", v.rssiDbm.value);
  if (v.snrDb.has) snprintf(snr, sizeof(snr), "%.1f", static_cast<double>(v.snrDb.value));
  snprintf(out.big, sizeof(out.big), "%s%sdBm %sdB", v.stale && v.rssiDbm.has ? "~" : "", rssi, snr);

  out.age[0] = '\0';
  if (v.ageS.has) {
    if (v.ageS.value < 100) snprintf(out.age, sizeof(out.age), "%lus", static_cast<unsigned long>(v.ageS.value));
    else snprintf(out.age, sizeof(out.age), "%lum", static_cast<unsigned long>(v.ageS.value / 60));
  }

  snprintf(out.power, sizeof(out.power), "TX%ddBm Q:%s", v.txDbm, qualityShort(v.quality));
  if (v.outRssiDbm.has && v.outSnrDb.has) {
    snprintf(out.outRight, sizeof(out.outRight), "O%d/%.0f", v.outRssiDbm.value, static_cast<double>(v.outSnrDb.value));
  } else {
    snprintf(out.outRight, sizeof(out.outRight), "O --");
  }

  char pdr[8] = "-";
  if (v.pdrPct.has) snprintf(pdr, sizeof(pdr), "%u%%", v.pdrPct.value);
  snprintf(out.counts, sizeof(out.counts), "TX%lu RX%lu PDR%s", static_cast<unsigned long>(v.tx),
           static_cast<unsigned long>(v.rx), pdr);

  snprintf(out.lossLeft, sizeof(out.lossLeft), "LOSS%lu RC%lu", static_cast<unsigned long>(v.lost),
           static_cast<unsigned long>(v.reconnects));
  snprintf(out.dutyRight, sizeof(out.dutyRight), "DC%lu.%02lu%%", static_cast<unsigned long>(v.dutyPpm / 10000),
           static_cast<unsigned long>((v.dutyPpm / 100) % 100));

  snprintf(out.rxLine, sizeof(out.rxLine), "%.25s", v.rxLine != nullptr ? v.rxLine : "");

  if (v.notice != nullptr) {
    snprintf(out.bottom, sizeof(out.bottom), "%s", v.notice);
  } else if (v.txLine != nullptr && v.txLine[0] != '\0') {
    snprintf(out.bottom, sizeof(out.bottom), "%.25s", v.txLine);
  } else if (v.uptimeS >= 3600) {
    snprintf(out.bottom, sizeof(out.bottom), "RAM LOG %lu UP %luh%02lum", static_cast<unsigned long>(v.logRows),
             static_cast<unsigned long>(v.uptimeS / 3600), static_cast<unsigned long>((v.uptimeS / 60) % 60));
  } else {
    snprintf(out.bottom, sizeof(out.bottom), "RAM LOG %lu UP %lum%02lus", static_cast<unsigned long>(v.logRows),
             static_cast<unsigned long>(v.uptimeS / 60), static_cast<unsigned long>(v.uptimeS % 60));
  }
}

constexpr size_t MSG_BIG_CHARS = 12;  // 10x20 font on 128 px
constexpr size_t MSG_MID_CHARS = 18;  // 7x13 bold on 128 px
constexpr uint8_t MSG_MAX_LINES = 3;

void layoutMessage(const char* text, MsgLayout& out) {
  out = MsgLayout{};
  const size_t len = strlen(text);
  if (len <= MSG_BIG_CHARS) {
    out.fontClass = 0;
    out.lines = 1;
    memcpy(out.line[0], text, len);
    out.line[0][len] = '\0';
    return;
  }
  out.fontClass = 1;
  size_t pos = 0;
  while (out.lines < MSG_MAX_LINES) {
    while (pos < len && text[pos] == ' ') pos++;
    if (pos >= len) break;
    const size_t remain = len - pos;
    size_t take = remain;
    size_t next = len;
    if (remain > MSG_MID_CHARS) {
      size_t brk = 0;
      for (size_t k = MSG_MID_CHARS; k > 0; --k) {  // last space that still fits on the line
        if (text[pos + k] == ' ') {
          brk = k;
          break;
        }
      }
      take = brk > 0 ? brk : MSG_MID_CHARS;
      next = brk > 0 ? pos + brk + 1 : pos + MSG_MID_CHARS;
    }
    memcpy(out.line[out.lines], text + pos, take);
    out.line[out.lines][take] = '\0';
    out.lines++;
    pos = next;
  }
  while (pos < len && text[pos] == ' ') pos++;
  if (pos < len && out.lines > 0) {  // more text than three lines: show that it was cut
    char* last = out.line[out.lines - 1];
    size_t n = strlen(last);
    if (n > MSG_MID_CHARS - 2) n = MSG_MID_CHARS - 2;
    last[n] = '.';
    last[n + 1] = '.';
    last[n + 2] = '\0';
  }
}

int slideOffsetPx(uint32_t ageMs, uint32_t durationMs, int distancePx) {
  if (durationMs == 0 || ageMs >= durationMs) return 0;
  const float u = 1.0f - static_cast<float>(ageMs) / static_cast<float>(durationMs);
  return static_cast<int>(static_cast<float>(distancePx) * u * u * u + 0.5f);
}

}  // namespace drivelink::field
