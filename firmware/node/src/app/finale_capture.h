// Cooperative bridge between the receive FIFO, the press gate, and the USB line writer.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "polyglot/capture.h"
#include "polyglot/capture_event.h"
#include "polyglot/matcher_gate.h"

namespace finale {

class UsbOutput {
 public:
  virtual ~UsbOutput() = default;
  virtual size_t available() const = 0;
  virtual size_t writeSome(const char* data, size_t size) = 0;
};

class CaptureOutput {
 public:
  CaptureOutput(polyglot::CaptureEngine& engine, polyglot::PressGate& gate)
      : engine_(engine), gate_(gate) {}

  // Called from CaptureEngine's completion callback, even when USB has no credit.
  void observe(const polyglot::Capture& capture, const polyglot::TriggerTable& table);

  // Only the multiplexer grants ownership of the sink. A started line owns it
  // until LF; a new normal diagnostic may be dropped while one is buffered.
  void pump(const char* boot, UsbOutput* sink, uint64_t nowMs,
            uint32_t throughSeq = UINT32_MAX);
  bool busy() const { return writingExperiment_ || normalAt_ > 0; }
  bool pendingThrough(uint32_t seq) const { return engine_.pendingThrough(seq); }

 private:
  void finish();

  polyglot::CaptureEngine& engine_;
  polyglot::PressGate& gate_;
  polyglot::RawEventEncoder raw_;
  polyglot::PressReport reports_[polyglot::CAPTURE_QUEUE]{};
  size_t reportHead_ = 0;
  bool writingExperiment_ = false;
  char normalRx_[256] = {};
  size_t normalSize_ = 0;
  size_t normalAt_ = 0;
  char rx_[256] = {};
  size_t rxSize_ = 0;
  size_t rxAt_ = 0;
  char chunk_[64] = {};
  size_t chunkSize_ = 0;
  size_t chunkAt_ = 0;
};

}  // namespace finale
