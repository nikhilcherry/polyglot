// Field-test runtime: ties the pure field/ modules to the running firmware. Compiled to
// nothing unless DRIVELINK_FIELD_TEST=1 (env `field` / `standalone`), so the default build is unchanged.
//
// main.cpp calls the hooks below; this file never touches the radio except through the
// TxGate (arm/disarm), and never changes any RF setting.
#pragma once

#include "config/field_config.h"

#if DRIVELINK_FIELD_TEST

#include <stdint.h>

#include "field/tx_gate.h"
#include "hal/board.h"
#include "link/duty_cycle.h"
#include "link/link_manager.h"
#include "link/peer_table.h"
#include "link/power_control.h"
#include "link/receive_pipeline.h"
#include "transport/lora_transport.h"

namespace drivelink::field_runtime {

// Everything the runtime observes. All objects outlive it (they are statics in main.cpp).
struct Context {
  const hal::Identity* identity;
  transport::LoraTransport* lora;
  field::TxGate* gate;
  link::ReceivePipeline* pipeline;
  link::LinkManager* linkManager;
  link::PeerTable* peers;
  link::PowerControl* apc;
  link::DutyCycleLimiter* duty;
  bool* oledOk;
};

// Prints FH + FI and applies AUTOARM. Call once at the end of setup().
void begin(const Context& ctx, uint32_t nowMs);

// One frame handed up by the radio, after the receive pipeline has judged it.
// `rttSampleAdded`/`rttMs`: a PONG produced a new round-trip sample.
void onFrame(const transport::RxFrame& frame, const protocol::Packet& pkt, const link::RxResult& result,
             bool rttSampleAdded, uint32_t rttMs, uint32_t nowMs);

// One MAC event (transmitted / delivered / dropped).
void onTxEvent(const link::TxEvent& ev, uint32_t measuredAirUs);

// Called once per loop: CRC-error deltas, connection tracking, log export, summary line.
void poll(uint32_t nowMs);

// PRG button, sampled every loop pass (pressed = pin LOW). Inert unless DRIVELINK_FIELD_LOCAL_ARM=1.
// Drives the local arming gesture (field/arm_gesture.h) and, while armed, checkpoint marks.
void pollButton(bool pressed, uint32_t nowMs);

// Handles "/info", "/arm", "/disarm", "/field", "/log", "/dump". Returns true if the line was a field command.
bool handleCommand(const char* line, uint32_t nowMs);

// Draws the field OLED layout into the RAM frame buffer: the status layout while disarmed, the animated
// full-screen message layout while armed.
void renderOled(uint32_t nowMs);

// How often renderOled() should run: fast while armed (animation), slow otherwise.
uint32_t displayRefreshMs();

}  // namespace drivelink::field_runtime

#endif  // DRIVELINK_FIELD_TEST
