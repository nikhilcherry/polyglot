#include "app/finale_usb.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace finale {
void UsbLines::progress(const polyglot::LightProgress& event) {
  using polyglot::LightStage;
  if (event.stage == LightStage::Idle || event.stage == LightStage::Received ||
      event.stage == LightStage::Acting) return;
  if (count_ == COUNT) {
    progressLost_ = true;
    return;
  }
  queue_[(first_ + count_) % COUNT] = event;
  ++count_;
}

size_t UsbLines::send(UsbOutput& sink, const char* data, size_t size) {
  const size_t n = std::min({sink.available(), size, size_t(64)});
  return n ? sink.writeSome(data, n) : 0;
}
void UsbLines::drain(UsbOutput& sink) {
  lineAt_ += send(sink, line_ + lineAt_, lineSize_ - lineAt_);
  if (lineAt_ == lineSize_) lineSize_ = lineAt_ = 0;
}
bool UsbLines::prepareEvent() {
  if (lossPending_) {
    lineSize_ = polyglot::encodeCaptureLossEvent(line_, sizeof(line_));
    lossPending_ = false;
  } else if (count_) {
    const auto ev = queue_[first_];
    first_ = (first_ + 1) % COUNT;
    --count_;
    const auto& m = ev.message;
    int n = std::snprintf(line_, sizeof(line_),
        "{\"ev\":\"fire\",\"rule\":%u,\"action\":%u,\"request_id\":\"%016llx\",\"stage\":\"%s\"%s%s%s}\n",
        unsigned(m.rule), unsigned(m.action), static_cast<unsigned long long>(m.id),
        polyglot::stageName(ev.stage), ev.error ? ",\"error\":\"" : "", ev.error ? ev.error : "",
        ev.error ? "\"" : "");
    if (n > 0 && size_t(n) < sizeof(line_)) lineSize_ = size_t(n);
  } else if (progressLost_) {
    constexpr char lost[] = "{\"ev\":\"error\",\"error\":\"unknown_result\"}\n";
    std::memcpy(line_, lost, sizeof(lost));
    lineSize_ = sizeof(lost) - 1;
    progressLost_ = false;
  }
  return lineSize_ != 0;
}
} // namespace finale
