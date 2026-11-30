// Link-layer and MAC timing (not RF settings; those are in radio_config.h).
#pragma once

#include <stdint.h>

#include "config/radio_config.h"

namespace drivelink::link_config {

// ---- PING/PONG -------------------------------------------------------------------
constexpr uint32_t PONG_TIMEOUT_MS = 2000;   // RTT is ~0.15-0.35 s; generous margin
constexpr uint32_t PONG_DELAY_MIN_MS = 20;   // random reply delay spreads multiple responders
constexpr uint32_t PONG_DELAY_MAX_MS = 200;
// Peer counts as connected while heard within this time: 3 nominal ping intervals.
constexpr uint32_t LINK_TIMEOUT_MS = 3 * radio_config::PING_INTERVAL_MS + radio_config::PING_JITTER_MS;
constexpr uint32_t PEER_FORGET_MS = 300000;  // drop a silent peer from the table after 5 min

static_assert(PONG_TIMEOUT_MS < radio_config::PING_INTERVAL_MS - radio_config::PING_JITTER_MS,
              "a ping cycle must close before the next ping can be due");
static_assert(PONG_DELAY_MAX_MS < PONG_TIMEOUT_MS / 2, "reply delay too long for the pong timeout");

// ---- MAC: listen before talk + random backoff (src/link/mac.*) ----------------------
// Every frame first waits a random number of slots in [0, CW), then checks the channel
// (CAD on LoRa). Busy -> CW doubles (up to MAX) and it waits again. The initial random wait
// is what separates two nodes that become ready at the same moment: without it both would
// check at once, both see a free channel and both transmit.
// A slot must be long enough that a node which starts its check one slot later already sees
// the earlier node's preamble. Bench-measured on the Heltec V3 (P1.6, XOSC standby):
//   CAD (4 symbols)                       4.6 ms avg, 5.2 ms max
//   CAD free -> RF on (stage 0.9 + SetTx/PA ramp 5.4)   6.3 ms
//   detectable by the other CAD after     ~2 symbols (~2 ms)
// -> two checks that start < ~8.4 ms apart can both see a free channel. 12 ms adds margin.
constexpr uint32_t MAC_SLOT_MS = 12;
constexpr uint8_t MAC_CW_MIN_SLOTS = 8;      // first attempt: 0..7 slots (0..84 ms)
constexpr uint8_t MAC_CW_MAX_SLOTS = 64;     // after repeated busy: up to 0..756 ms
constexpr uint8_t MAC_CW_CONTROL_SLOTS = 2;  // ACKs: 0..1 slot after the turnaround
// While the duty-cycle limiter refuses a frame, it is re-tried this often until it expires.
constexpr uint32_t MAC_DUTY_RECHECK_MS = 1000;

// ---- Reliable delivery (ACK_REQUESTED frames) --------------------------------------
// Receiver: waits ACK_TURNAROUND_MS after the frame (so the sender is back in receive),
// then sends the ACK with priority over all queued traffic.
// Sender: after transmitting, holds its own non-ACK traffic and waits ACK_TIMEOUT_MS for
// the ACK. No ACK -> retry after a random backoff that doubles per retry:
//   retry k (1..MAX) waits uniform[RETRY_BACKOFF_MIN_MS, RETRY_BACKOFF_MAX_MS << (k-1)].
// A message counts as failed after 1 + MAX_RETRIES attempts, or when its class TTL expires.
constexpr uint32_t ACK_TURNAROUND_MS = 10;
constexpr uint32_t ACK_TIMEOUT_MS = 160;     // checked against the ACK airtime in airtime_budget.h
constexpr uint32_t RETRY_BACKOFF_MIN_MS = 20;
constexpr uint32_t RETRY_BACKOFF_MAX_MS = 200;

// ---- Priority classes (src/link/tx_queue.*) ----------------------------------------
// Strict priority, best class first. CONTROL (ACKs) sits above the five application classes.
// A frame is dropped when it is older than its class TTL (stale); reliable frames are also
// dropped after MAX_RETRIES retries. A lower class can never delay a higher one by more than
// one frame already on air: the scheduler will not start a frame if a higher-class frame
// becomes ready before it would finish.
struct ClassPolicy {
  uint32_t ttlMs;      // max age from enqueue to (last) transmission
  uint8_t maxRetries;  // only used for frames that request an ACK
};
// Index = TxClass value (CONTROL, ALERT, INTENT, TELEMETRY, HEARTBEAT, TEXT).
constexpr ClassPolicy CLASS_POLICY[] = {
    {300, 0},    // CONTROL: an ACK later than the sender's timeout is useless
    {2000, 3},   // ALERT: reserved type (Phase 4); short TTL, most retries
    {1000, 2},   // INTENT: reserved type (Phase 4); stale quickly
    {2000, 0},   // TELEMETRY: reserved type (Phase 4); a newer sample supersedes an older one
    {1500, 0},   // HEARTBEAT: PING/PONG; a PONG is useless after the pinger's 2 s timeout
    {10000, 3},  // TEXT / DEBUG
};
constexpr uint8_t TEXT_MAX_RETRIES = CLASS_POLICY[5].maxRetries;

static_assert(CLASS_POLICY[4].ttlMs + PONG_DELAY_MAX_MS <= PONG_TIMEOUT_MS,
              "a PONG must expire before the pinger stops waiting for it");
static_assert(ACK_TURNAROUND_MS < ACK_TIMEOUT_MS, "turnaround longer than the ACK timeout");

}  // namespace drivelink::link_config
