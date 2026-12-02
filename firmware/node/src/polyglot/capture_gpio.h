// Receive-only ESP32-S3 adapter for the VS1838B on GPIO4. It never drives a pin.
//
// A short interrupt records each edge. The PCNT peripheral counts the same edges without
// the CPU in two units with different rollover limits. CaptureEngine checks both. This replaces IRrecv, which stops
// recording while its buffer is handed over and can't prove nothing was missed. Don't
// create an IRrecv on the same pin: it would take over the interrupt.
//
// Host tests don't cover this file. Edge coverage on a real board is a docs/BENCH.md check.
#pragma once

#if defined(ARDUINO)

#include "polyglot/capture.h"

namespace polyglot {

constexpr int IR_RECEIVE_PIN = 4;

class GpioEdgeSource : public EdgeSource {
 public:
  // Call once from setup(), on the core that runs loop(), so the interrupt and poll()
  // share a core. Returns true only if the hardware edge counter is running. If it
  // returns false, captures still work but experiments must stay refused.
  bool begin();

  bool pop(Edge& out) override;
  EdgeStatus status() override;
  uint32_t dropped() override;

 private:
  bool hardwareCounter_ = false;
};

// Microsecond clock used for edge times. Use it for every engine call.
uint64_t captureNowUs();

}  // namespace polyglot

#endif  // ARDUINO
