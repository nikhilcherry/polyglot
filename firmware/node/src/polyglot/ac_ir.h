// Passive diagnostics from the IR receiver on Node A.
#pragma once

#include "polyglot/capture.h"

namespace polyglot {

bool acDecode(const Capture& capture, uint32_t& state);

struct AcMonitor {
  uint32_t captures = 0, seenState = 0;
  uint16_t lastCount = 0;
  bool seen = false;

  void observe(const Capture& capture);
};

}  // namespace polyglot
