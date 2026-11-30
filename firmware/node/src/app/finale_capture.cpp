#include "finale_capture.h"

#include <algorithm>
#include <cstring>

namespace finale {

void CaptureOutput::finish() {
  engine_.popFront();
  reportHead_ = (reportHead_ + 1) % polyglot::CAPTURE_QUEUE;
  writingExperiment_ = false;
  rxSize_ = rxAt_ = chunkSize_ = chunkAt_ = 0;
  raw_ = polyglot::RawEventEncoder{};
}

void CaptureOutput::observe(const polyglot::Capture& capture, const polyglot::TriggerTable& table) {
  const auto report = gate_.observe(polyglot::analyse(capture, table));
  if (capture.inExperiment) {
    // Called immediately before the engine appends the raw record to its FIFO.
    reports_[(reportHead_ + engine_.queued()) % polyglot::CAPTURE_QUEUE] = report;
  } else if (report.hasCode && !normalSize_) {
    normalSize_ = polyglot::encodeRxEvent(capture, report.code, report.repeat,
                                           normalRx_, sizeof(normalRx_));
  }
}

void CaptureOutput::pump(const char* boot, UsbOutput* sink, uint64_t nowMs, uint32_t throughSeq) {
  const auto* capture = engine_.front();
  if (normalAt_ || !capture) {
    if (sink && normalSize_) {
      const size_t ready = std::min({sink->available(), normalSize_ - normalAt_, sizeof(chunk_)});
      if (ready) normalAt_ += sink->writeSome(normalRx_ + normalAt_, ready);
      if (normalAt_ == normalSize_) normalSize_ = normalAt_ = 0;
    }
    return;
  }
  if (capture->seq > throughSeq) return;
  if (!sink) {
    engine_.noteUnavailable();
    gate_.block(nowMs);
    if (!writingExperiment_) finish();
    return;
  }
  if (!writingExperiment_) {
    writingExperiment_ = true;
    if (!raw_.begin(*capture, boot, engine_.experimentId())) {
      engine_.noteUnavailable();
      gate_.block(nowMs);
    }
    const auto& report = reports_[reportHead_];
    if (report.hasCode) {
      rxSize_ = polyglot::encodeRxEvent(*capture, report.code, report.repeat, rx_, sizeof(rx_));
    }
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
