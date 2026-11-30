#include "finale_capture.h"

#include <algorithm>
#include <cstring>

namespace finale {

void CaptureOutput::finish() {
  engine_.popFront();
  observed_ = false;
  rxSize_ = rxAt_ = chunkSize_ = chunkAt_ = 0;
  raw_ = polyglot::RawEventEncoder{};
}

void CaptureOutput::pump(const polyglot::TriggerTable& table, const char* boot, UsbOutput* sink,
                         uint64_t nowMs, uint32_t throughSeq) {
  const auto* capture = engine_.front();
  if (!capture) return;
  if (!observed_) {
    if (capture->inExperiment && capture->seq > throughSeq) return;
    const auto report = gate_.observe(polyglot::analyse(*capture, table));
    observed_ = true;
    if (sink && capture->inExperiment && !raw_.begin(*capture, boot, engine_.experimentId())) {
      engine_.noteUnavailable();
      gate_.block(nowMs);
    }
    if (sink && report.hasCode) {
      rxSize_ = polyglot::encodeRxEvent(*capture, report.code, report.repeat, rx_, sizeof(rx_));
    }
  }
  if (!sink) {
    if (capture->inExperiment) {
      engine_.noteUnavailable();
      gate_.block(nowMs);
    }
    finish();
    return;
  }
  if (chunkAt_ == chunkSize_) {
    chunkAt_ = 0;
    chunkSize_ = 0;
    if (raw_.busy()) {
      chunkSize_ = raw_.read(chunk_, sizeof(chunk_));
    } else if (rxAt_ < rxSize_) {
      chunkSize_ = std::min(sizeof(chunk_), rxSize_ - rxAt_);
      std::memcpy(chunk_, rx_ + rxAt_, chunkSize_);
      rxAt_ += chunkSize_;
    }
  }
  if (chunkAt_ < chunkSize_) {
    const size_t ready = std::min(sink->available(), chunkSize_ - chunkAt_);
    if (ready) chunkAt_ += sink->writeSome(chunk_ + chunkAt_, ready);
  }
  if (!raw_.busy() && rxAt_ == rxSize_ && chunkAt_ == chunkSize_) finish();
}

}  // namespace finale
