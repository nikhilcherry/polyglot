#include "field/log_ring.h"

#include <stdio.h>
#include <string.h>

namespace drivelink::field {

namespace {
enum : uint16_t {
  F_PEER = 1 << 0, F_SEQ = 1 << 1, F_RSSI = 1 << 2, F_SNR = 1 << 3, F_TX = 1 << 4,
  F_AIR_MEAS = 1 << 5, F_AIR_CALC = 1 << 6, F_LAT = 1 << 7,
};

int16_t scaled(float v, float k) {
  const float x = v * k;
  return static_cast<int16_t>(x < 0 ? x - 0.5f : x + 0.5f);
}
}  // namespace

uint8_t StringPool::intern(const char* s) {
  if (s == nullptr || s[0] == '\0') return 0;
  for (uint8_t i = 1; i < count_; ++i) {
    if (strncmp(text_[i], s, MAX_LEN) == 0 && strlen(s) <= MAX_LEN) return i;
  }
  if (count_ >= CAPACITY - 1) {
    if (strcmp(text_[CAPACITY - 1], "POOL_FULL") != 0) snprintf(text_[CAPACITY - 1], MAX_LEN + 1, "POOL_FULL");
    return CAPACITY - 1;
  }
  snprintf(text_[count_], MAX_LEN + 1, "%s", s);
  return count_++;
}

const char* StringPool::get(uint8_t index) const {
  if (index == 0 || index >= CAPACITY) return nullptr;
  return text_[index];
}

void LogRing::push(const PktEvent& e) {
  if (cap_ == 0) return;
  LogRow r{};
  r.ms = e.atMs;
  if (e.peerId.has) { r.flags |= F_PEER; r.peer = e.peerId.value; }
  if (e.seq.has) { r.flags |= F_SEQ; r.seq = e.seq.value; }
  if (e.rssiDbm.has) { r.flags |= F_RSSI; r.rssiDeci = scaled(e.rssiDbm.value, 10.0f); }
  if (e.snrDb.has) { r.flags |= F_SNR; r.snrCenti = scaled(e.snrDb.value, 100.0f); }
  if (e.txDbm.has) { r.flags |= F_TX; r.txDbm = static_cast<int8_t>(e.txDbm.value); }
  if (e.airMeasUs.has) { r.flags |= F_AIR_MEAS; r.airMeasUs = e.airMeasUs.value; }
  if (e.airCalcUs.has) { r.flags |= F_AIR_CALC; r.airCalcUs = e.airCalcUs.value; }
  if (e.latencyMs.has) { r.flags |= F_LAT; r.latMs = e.latencyMs.value; }
  r.kind = pool_.intern(e.kind);
  r.type = pool_.intern(e.type);
  r.dir = pool_.intern(e.dir);
  r.status = pool_.intern(e.status);

  rows_[head_] = r;
  head_ = (head_ + 1) % cap_;
  if (count_ < cap_) count_++;
  else overwritten_++;
  total_++;
}

bool LogRing::get(size_t i, uint32_t nodeId, PktEvent& out) const {
  if (i >= count_) return false;
  const size_t oldest = (head_ + cap_ - count_) % cap_;
  const LogRow& r = rows_[(oldest + i) % cap_];
  out = PktEvent{};
  out.atMs = r.ms;
  out.nodeId = nodeId;
  if (r.flags & F_PEER) out.peerId = r.peer;
  if (r.flags & F_SEQ) out.seq = r.seq;
  if (r.flags & F_RSSI) out.rssiDbm = static_cast<float>(r.rssiDeci) / 10.0f;
  if (r.flags & F_SNR) out.snrDb = static_cast<float>(r.snrCenti) / 100.0f;
  if (r.flags & F_TX) out.txDbm = static_cast<int>(r.txDbm);
  if (r.flags & F_AIR_MEAS) out.airMeasUs = r.airMeasUs;
  if (r.flags & F_AIR_CALC) out.airCalcUs = r.airCalcUs;
  if (r.flags & F_LAT) out.latencyMs = r.latMs;
  out.kind = pool_.get(r.kind) ? pool_.get(r.kind) : "PKT";
  out.type = pool_.get(r.type);
  out.dir = pool_.get(r.dir);
  const char* st = pool_.get(r.status);
  out.status = st ? st : "";
  return true;
}

size_t formatDumpBegin(char* buf, size_t n, uint32_t nodeId, const LogRing& ring, uint32_t uptimeMs) {
  const int w = snprintf(buf, n,
                         "FD begin node=%08lX storage=RAM persisted=0 rows=%lu overwritten=%lu total=%lu "
                         "uptime_ms=%lu capacity=%lu",
                         static_cast<unsigned long>(nodeId), static_cast<unsigned long>(ring.size()),
                         static_cast<unsigned long>(ring.overwritten()), static_cast<unsigned long>(ring.totalPushed()),
                         static_cast<unsigned long>(uptimeMs), static_cast<unsigned long>(ring.capacity()));
  return w < 0 ? 0 : (static_cast<size_t>(w) >= n ? n - 1 : static_cast<size_t>(w));
}

size_t formatDumpEnd(char* buf, size_t n, size_t rows, uint32_t skipped) {
  const int w = snprintf(buf, n, "FD end rows=%lu skipped=%lu", static_cast<unsigned long>(rows),
                         static_cast<unsigned long>(skipped));
  return w < 0 ? 0 : (static_cast<size_t>(w) >= n ? n - 1 : static_cast<size_t>(w));
}

}  // namespace drivelink::field
