// One owner for every outbound USB byte. A partially written line holds the
// UART until its LF, including while another request is received.
#pragma once
#include "app/finale_capture.h"
#include "polyglot/messages.h"

namespace finale {
class UsbLines {
 public:
  void progress(const polyglot::LightProgress& event);
  void captureLoss() { lossPending_ = true; }

  // Api owns a frozen, NUL-terminated reply with a sequence fence. Keep the
  // staged reply alive until its last byte has left the application buffer.
  template<class Api>
  void pump(Api& api, CaptureOutput& captures, const polyglot::TriggerTable& table,
            const char* boot, UsbOutput& sink, uint64_t nowMs) {
    if (!sink.available()) return;
    if (captures.busy()) {
      captures.pump(table, boot, &sink, nowMs);
      return;
    }
    if (lineSize_) {
      drain(sink);
      return;
    }
    if (api.reply()) {
      if (replyAt_ == 0) {
        if (captures.pendingThrough(api.throughSeq())) {
          captures.pump(table, boot, &sink, nowMs, api.throughSeq());
          return;
        }
        api.refreshReplyHealth();
      }
      replyAt_ += send(sink, api.reply() + replyAt_, api.replySize() - replyAt_);
      if (replyAt_ == api.replySize()) {
        replyAt_ = 0;
        api.consumeReply();
      }
      return;
    }
    if (prepareEvent()) drain(sink);
    else captures.pump(table, boot, &sink, nowMs);
  }

 private:
  static size_t send(UsbOutput&, const char*, size_t);
  void drain(UsbOutput&);
  bool prepareEvent();
  static constexpr unsigned COUNT = 16;
  polyglot::LightProgress queue_[COUNT]{};
  unsigned first_ = 0, count_ = 0;
  bool lossPending_ = false, progressLost_ = false;
  char line_[256]{};
  size_t lineSize_ = 0, lineAt_ = 0, replyAt_ = 0;
};
} // namespace finale
