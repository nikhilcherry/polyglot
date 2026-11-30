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

  // Run once per loop while no other line owns USB. A null sink drains normal
  // captures with the laptop unplugged; hardware rules still observe every frame.
  // Optionally hold the first raw capture after a pending reply's sequence fence.
  void pump(const polyglot::TriggerTable& table, const char* boot, UsbOutput* sink,
            uint64_t nowMs, uint32_t throughSeq = UINT32_MAX);

  bool busy() const { return observed_; }
  bool pendingThrough(uint32_t seq) const { return engine_.pendingThrough(seq); }

 private:
  void finish();

  polyglot::CaptureEngine& engine_;
  polyglot::PressGate& gate_;
  polyglot::RawEventEncoder raw_;
  bool observed_ = false;
  char rx_[256] = {};
  size_t rxSize_ = 0;
  size_t rxAt_ = 0;
  char chunk_[64] = {};
  size_t chunkSize_ = 0;
  size_t chunkAt_ = 0;
};

}  // namespace finale
