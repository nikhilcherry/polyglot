#include "button.h"

namespace drivelink::input {

ButtonEvent ButtonDecoder::update(bool pressed, uint32_t nowMs) {
  if (pressed != raw_) {  // level changed: restart the debounce timer
    raw_ = pressed;
    rawSinceMs_ = nowMs;
  }
  if (raw_ != stable_ && nowMs - rawSinceMs_ >= DEBOUNCE_MS) {
    stable_ = raw_;
    if (stable_) {
      pressedAtMs_ = rawSinceMs_;  // the press began when the level first changed
      longReported_ = false;
    } else if (!longReported_) {
      return ButtonEvent::Click;
    }
  }
  if (stable_ && !longReported_ && nowMs - pressedAtMs_ >= LONG_PRESS_MS) {
    longReported_ = true;
    return ButtonEvent::LongPress;
  }
  return ButtonEvent::None;
}

}  // namespace drivelink::input
