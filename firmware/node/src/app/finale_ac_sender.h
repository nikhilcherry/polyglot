// Local cooling commands for the optional GPIO21 remote on enrolled Node B.
#pragma once

#include <cstdint>

#if defined(POLYGLOT_AC_REMOTE) && defined(POLYGLOT_B_IR_PIN)
namespace polyglot::ac_sender {
enum class Command { Set, Increase, Decrease, On, Off };
enum class Result { Emitted, NeedSetpoint, OutOfRange, Busy, Unavailable, StorageError, Uncertain };

// Restore Node B's last completed command without driving its transmitter.
void begin();
// Last completed command: 0 unknown, -1 off, or the cooling setpoint in Celsius.
int lastSetpoint();
#if defined(POLYGLOT_AC_WIRED) && defined(ARDUINO)
// Emitter pin readings from the last transmission (0 samples = none yet).
void padCheck(uint32_t& high, uint32_t& samples);
// Saved standalone command: high byte Node A, low byte Node B, 0xFF = silent.
constexpr uint16_t NO_AUTO = 0xFFFF;
uint16_t loadAuto();
bool saveAuto(uint16_t value);
#endif
#ifdef POLYGLOT_A_IR_PIN
bool repeatArmed();
bool setRepeatArmed(bool enabled);
// 17..30 cools; 0 sends the power-off frame.
Result sendRepeat(int temperature);
#endif
// Only Set takes a value. On restores the last cooling setpoint (initially 24).
// Relative commands change by one degree and require a known cooling state.
// Emitted means the full RMT pattern completed and the new setting is durable.
Result send(Command command, int value = 0);
}
#endif
