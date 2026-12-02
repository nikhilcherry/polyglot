// USB-controlled optical loopback on the enrolled Node B. The stock finale
// images do not include this code.
#pragma once

#ifdef POLYGLOT_B_IR_PIN
#include <driver/rmt.h>
namespace polyglot::ir_probe {
constexpr auto CHANNEL = RMT_CHANNEL_0;
enum class Admission { Reserved, Busy, Unavailable };
// Serial probes and local AC commands share the same pin and RMT channel.
Admission reserveTransmitter();
void releaseTransmitter();
bool isReady();
void begin();
#ifdef POLYGLOT_A_IR_PIN
void beginNodeA();
#endif
// True only when a complete STATUS was read with space to send its reply.
bool poll();
void writeStatus(const char* nodeReadiness);
}
#endif
