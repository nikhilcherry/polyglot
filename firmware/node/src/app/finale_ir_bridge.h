// IR bridge from Shreyas's Wormhole firmware (src/ir/ir_bridge.h), merged into the wired AC image.
// Learn any remote and replay it, locally or on the other board over LoRa.
//
// It reuses Polyglot's own receiver capture (GPIO4) and IR LED channel instead of a second
// driver on those pins:
//   - every capture on Node A is run through IRremoteESP8266's decoders
//   - a replay borrows the LED pin from the AC sender's RMT channel, under the same
//     transmitter reservation, and gives it back afterwards
//
// USB on Node A (one command line, one reply line, like the rest of A's console):
//   IRRX?                                   -> IRRX <n> <PROTO> <0xHEX> <bits> | IRRX <n> NONE
//   IR SEND <PROTO> <0xHEX> <bits>          -> IRTX OK|FAILED|BUSY ... (A's own LED)
//   IR REMOTE <PROTO> <0xHEX> <bits>        -> IRTX QUEUED LORA ... (B replays it)
//   @ir send ... / @ir remote ...           (Wormhole spelling, same meaning)
// LoRa wire format (A -> B): "IR <PROTO> <0xHEX> <bits>", at most 46 bytes.
#pragma once
#if defined(POLYGLOT_IR_BRIDGE) && defined(ARDUINO)
#include <cstddef>
#include <cstdint>
#include "polyglot/capture.h"

namespace finale::ir_bridge {
constexpr size_t SPEC_MAX = 160;   // "<PROTO> <0x + 128 hex digits> <bits>"
constexpr uint32_t SELF_MUTE_MS = 500;

void begin();
// Called after (and before) every IR emission on this board, from any task.
void noteOwnEmission();
// Node A: decode one finished capture from the receiver.
void observe(const polyglot::Capture& capture);
// Last decoded press: "IRRX <n> <PROTO> <0xHEX> <bits>" or "IRRX <n> NONE".
void formatLast(char* out, size_t capacity);
// Checks "<PROTO> <0xHEX> <bits>". Returns nullptr if fine, otherwise the reason.
const char* check(const char* spec);
// Sends a code on `pin` now (blocks for the frame). Writes the IRTX reply line.
bool transmit(const char* spec, int pin, char* reply, size_t capacity);
// Node B: a code received over LoRa, replayed by poll() from the main loop.
void queueRemote(const char* spec, size_t length);
// Node B: replays a queued code if the transmitter is free.
void poll(int pin);
uint32_t replayed();
}  // namespace finale::ir_bridge
#endif
