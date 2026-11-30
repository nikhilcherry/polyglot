// Push-button decoder: debounce plus click / long-press classification. Pure C++: the
// caller samples the pin and passes the time in, so it is host-testable and never blocks.
//
//   press < LONG_PRESS_MS, then release  -> Click (reported on release)
//   held   >= LONG_PRESS_MS              -> LongPress (reported once, while still held,
//                                           so the user gets feedback without letting go)
// A level must be stable for DEBOUNCE_MS before it counts. Bounces shorter than that
// are ignored.
#pragma once

#include <stdint.h>

namespace drivelink::input {

enum class ButtonEvent : uint8_t { None, Click, LongPress };

class ButtonDecoder {
 public:
  static constexpr uint32_t DEBOUNCE_MS = 30;
  static constexpr uint32_t LONG_PRESS_MS = 700;

  // `pressed` = raw pin level already converted to "pressed?" (active-low inverted).
  ButtonEvent update(bool pressed, uint32_t nowMs);
  bool isPressed() const { return stable_; }

 private:
  bool raw_ = false;
  bool stable_ = false;
  uint32_t rawSinceMs_ = 0;
  uint32_t pressedAtMs_ = 0;
  bool longReported_ = false;
};

}  // namespace drivelink::input
