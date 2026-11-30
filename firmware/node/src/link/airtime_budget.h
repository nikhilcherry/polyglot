// Compile-time airtime and duty-cycle budget for every DriveLink packet type, using the
// configured LoRa modulation. The build fails if the nominal traffic plan cannot meet
// the enforced duty-cycle limit.
#pragma once

#include <stdint.h>

#include "config/link_config.h"
#include "config/radio_config.h"
#include "protocol/ack_payload.h"
#include "protocol/codec.h"
#include "protocol/diag_payload.h"
#include "transport/lora_airtime.h"
#include "transport/lora_modulation.h"

namespace drivelink::link::airtime_budget {

namespace rc = radio_config;
namespace lc = link_config;

constexpr transport::LoraModulation MODULATION = transport::CONFIGURED_MODULATION;

// Frame sizes (DriveLink bytes = LoRa payload bytes).
constexpr size_t PING_BYTES = protocol::PACKET_OVERHEAD + protocol::PING_PAYLOAD_SIZE;  // 18
constexpr size_t PONG_BYTES = protocol::PACKET_OVERHEAD + protocol::PONG_PAYLOAD_SIZE;  // 30
constexpr size_t ACK_BYTES = protocol::PACKET_OVERHEAD + protocol::ACK_PAYLOAD_SIZE;   // 26
constexpr size_t MAX_BYTES = protocol::MAX_PACKET_SIZE;                                 // 64
constexpr uint8_t TEXT_MAX_RETRIES = lc::TEXT_MAX_RETRIES;                              // 3

constexpr uint32_t PING_US = transport::loraAirtimeUs(MODULATION, PING_BYTES);
constexpr uint32_t PONG_US = transport::loraAirtimeUs(MODULATION, PONG_BYTES);
constexpr uint32_t ACK_US = transport::loraAirtimeUs(MODULATION, ACK_BYTES);
constexpr uint32_t MAX_US = transport::loraAirtimeUs(MODULATION, MAX_BYTES);

// The two ACK quality bytes are free: 24 and 26 bytes are both 8 coded blocks at SF7/CR4/5.
static_assert(rc::SPREADING_FACTOR != 7 || rc::CODING_RATE_DENOM != 5 ||
                  ACK_US == transport::loraAirtimeUs(MODULATION, protocol::PACKET_OVERHEAD + 6),
              "ACK quality bytes now cost airtime: revisit ACK_PAYLOAD_SIZE");

// Worst case for one reliable max-size message (sender side): all attempts transmitted.
constexpr uint32_t RELIABLE_MAX_WORST_SENDER_US = MAX_US * (1u + TEXT_MAX_RETRIES);
// ... and the receiver's side: one ACK per copy it hears.
constexpr uint32_t RELIABLE_WORST_RECEIVER_US = ACK_US * (1u + TEXT_MAX_RETRIES);

// The ACK timeout must cover: receiver turnaround, its backoff (CW_CONTROL slots), one
// channel check (< 1 slot), the ACK on air plus the measured TX overhead, and 30 ms of loop
// and interrupt latency on both nodes.
constexpr uint32_t ACK_WAIT_NEEDED_MS =
    lc::ACK_TURNAROUND_MS + lc::MAC_CW_CONTROL_SLOTS * lc::MAC_SLOT_MS + lc::MAC_SLOT_MS +
    (ACK_US + rc::TX_OVERHEAD_ALLOWANCE_US + 999) / 1000 + 30;
static_assert(lc::ACK_TIMEOUT_MS >= ACK_WAIT_NEEDED_MS, "ACK_TIMEOUT_MS too short for the ACK path");

// Nominal per-node load in a two-node network, per ping interval: one own PING plus one
// PONG answering the peer's PING. With N peers, a node sends one PING + N PONGs.
constexpr uint32_t PER_INTERVAL_TWO_NODE_US = PING_US + PONG_US;

// Duty cycle in parts per million, using the SHORTEST possible interval (interval - jitter).
constexpr uint64_t worstCasePpm(uint32_t airtimeUs) {
  return static_cast<uint64_t>(airtimeUs) * 1000000ull /
         (static_cast<uint64_t>(rc::PING_INTERVAL_MS - rc::PING_JITTER_MS) * 1000ull);
}
constexpr uint64_t TWO_NODE_WORST_PPM = worstCasePpm(PER_INTERVAL_TWO_NODE_US);

static_assert(TWO_NODE_WORST_PPM <= rc::DUTY_CYCLE_ENFORCED_PERMILLE * 1000ull,
              "nominal PING/PONG plan exceeds the enforced duty-cycle limit");

// The same plan as the limiter actually charges it (each frame + TX overhead allowance).
constexpr uint64_t TWO_NODE_CHARGED_WORST_PPM =
    worstCasePpm(PER_INTERVAL_TWO_NODE_US + 2 * rc::TX_OVERHEAD_ALLOWANCE_US);
static_assert(TWO_NODE_CHARGED_WORST_PPM <= rc::DUTY_CYCLE_ENFORCED_PERMILLE * 1000ull,
              "PING/PONG plan with TX overhead exceeds the enforced duty-cycle limit");

}  // namespace drivelink::link::airtime_budget
