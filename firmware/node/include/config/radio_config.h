// THE single place where DriveLink's LoRa RF settings are defined.
//
// Status: APPROVED for bench testing 2026-11-07 (D-022). Open legal items remain in
// docs/rf-regulatory-notes.md section 7; the project owner accepted them.
// Intended regime: G.S.R. 853(E), 2021, Table II "Tracking, Tracing and Data Acquisition
// Devices" (which lists collision avoidance): 865-868 MHz, <= 500 mW e.r.p., Adaptive Power
// Control REQUIRED, duty cycle <= 2.5% (not a network access point), bandwidth <= 200 kHz.
//
// Two separate edits are needed before the radio may transmit:
//   1. SETTINGS_APPROVED = true   once the values below are approved, and
//   2. RF_TX_ENABLED     = true   to actually allow transmission.
// The static_asserts below refuse to compile if TX is enabled without approval, or if any
// value leaves the Table II envelope or the prototype power ceiling.
#pragma once

#include <stdint.h>

namespace drivelink::radio_config {

// ---- Safety gate ---------------------------------------------------------------
constexpr bool SETTINGS_APPROVED = true;   // approved by the project owner 2026-11-07 (D-022)
constexpr bool RF_TX_ENABLED = true;       // enabled 2026-11-07 (D-022)

// ---- LoRa modulation (approved, D-022) -----------------------------------------
constexpr float FREQUENCY_MHZ = 866.0f;   // carrier centre frequency
constexpr float BANDWIDTH_KHZ = 125.0f;   // LoRa signal bandwidth
constexpr uint8_t SPREADING_FACTOR = 7;   // SF7
constexpr uint8_t CODING_RATE_DENOM = 5;  // coding rate 4/5
constexpr uint16_t PREAMBLE_SYMBOLS = 8;
constexpr uint8_t SYNC_WORD = 0x12;       // LoRa "private network" sync word
constexpr bool LORA_CRC_ON = true;        // 2-byte LoRa payload CRC
constexpr bool LORA_EXPLICIT_HEADER = true;
constexpr bool LORA_LDRO = false;         // low-data-rate optimisation: off at SF7/125 kHz

// ---- Transmit power: CONDUCTED, at the SX1262 RF pin (not ERP) --------------------
// The Adaptive Power Control loop (src/link/power_control.*) chooses the power within
// [TX_POWER_MIN_DBM, TX_POWER_MAX_DBM]. ERP = conducted - feedline loss + antenna gain
// (dBd); see docs/rf-regulatory-notes.md section 3.
constexpr int8_t TX_POWER_MAX_DBM = 0;      // prototype ceiling (conservative, configurable)
constexpr int8_t TX_POWER_MIN_DBM = -9;     // SX1262 lowest programmable output
constexpr int8_t TX_POWER_INITIAL_DBM = 0;  // start at the ceiling until a peer reports back

// ---- Adaptive Power Control -----------------------------------------------------
// Link margin = min(SNR - APC_SNR_REQUIRED_DB, RSSI - APC_SENSITIVITY_DBM), as reported
// by the peer for OUR transmissions. Aim for APC_TARGET_MARGIN_DB +/- hysteresis.
constexpr float APC_TARGET_MARGIN_DB = 10.0f;
constexpr float APC_HYSTERESIS_DB = 3.0f;
constexpr int8_t APC_MAX_STEP_DB = 3;
constexpr float APC_SNR_REQUIRED_DB = -7.5f;     // SF7 demodulation floor (Semtech)
constexpr float APC_SENSITIVITY_DBM = -121.0f;   // conservative vs datasheet ~-124 dBm @ SF7/125
constexpr uint8_t APC_MISSES_BEFORE_STEP_UP = 1;

// ---- Traffic policy & duty cycle --------------------------------------------------
constexpr uint32_t PING_INTERVAL_MS = 10000;  // nominal, randomised by +/- jitter below
constexpr uint32_t PING_JITTER_MS = 1000;
// Table II: <= 2.5% for devices that are not network access points. Tobs is not defined
// in G.S.R. 853(E). We assume 1 h (EN 300 220 default, to be verified) and enforce a
// stricter firmware limit than the regulation, for margin.
constexpr uint16_t DUTY_CYCLE_REGULATORY_PERMILLE = 25;  // 2.5%
constexpr uint16_t DUTY_CYCLE_ENFORCED_PERMILLE = 20;    // 2.0% hard firmware limit
constexpr uint32_t DUTY_CYCLE_WINDOW_MS = 3600000;       // Tobs = 1 h (assumption)
// Charged to the duty-cycle limiter on top of the datasheet airtime of every frame.
// Measured on both boards (P1.5): transmit() takes 6.9-7.0 ms longer than the computed
// airtime (standby->TX switch, PA ramp, TX_DONE polling). We cannot tell how much of
// that radiates, so we charge all of it, rounded up.
constexpr uint32_t TX_OVERHEAD_ALLOWANCE_US = 8000;

// ---- Channel activity detection (listen before talk, P1.6) -------------------------
// CAD is a RECEIVE operation: it does not transmit and is not charged to the duty cycle.
// Values are RadioLib 7.8.1's SX126x defaults (SX126x::setCad(), which cites Semtech
// DS.SX1261-2 rev 1.1 p.92): 4 symbols, detPeak = SF + 13, detMin = 10. At SF7/125 kHz a
// 4-symbol CAD lasts ~4.1 ms plus processing. Detection reliability is measured on the
// bench (docs/bench-p16-reliability.md), not assumed.
constexpr uint8_t CAD_SYMBOLS = 4;
constexpr uint8_t CAD_DET_PEAK = SPREADING_FACTOR + 13;
constexpr uint8_t CAD_DET_MIN = 10;
// Exit mode CAD_GOTO_RX: when CAD detects a frame the radio switches straight to RX and
// receives it, instead of losing the frame whose preamble it just detected. RX then stays
// open for at most this long (longer than the largest frame, 118 ms).
constexpr uint32_t CAD_RX_TIMEOUT_US = 200000;
// Keep the TCXO running in standby (RadioLib setStandbyXOSC, also sets the RX/TX fallback
// mode to STDBY_XOSC). Default STDBY_RC switches the TCXO off, and every standby->CAD/TX/RX
// transition then waits RadioLib's 5 ms TCXO start-up: measured on the bench as CAD ~9.8 ms
// instead of ~5 ms and RF on ~6.5 ms after the TX call. That gap is exactly where two nodes
// can both find the channel free. No effect on frequency, power or modulation; costs the
// TCXO's standby current (bench boards are USB-powered).
constexpr bool RADIO_STANDBY_XOSC = true;

// ---- Envelope the settings must stay within ----------------------------------------
constexpr float BAND_MIN_MHZ = 865.0f;
constexpr float BAND_MAX_MHZ = 868.0f;
constexpr float MAX_BANDWIDTH_KHZ = 200.0f;
constexpr int8_t PROTOTYPE_TX_POWER_CEILING_DBM = 0;

static_assert(!RF_TX_ENABLED || SETTINGS_APPROVED,
              "RF_TX_ENABLED requires SETTINGS_APPROVED (see docs/rf-regulatory-notes.md)");
static_assert(FREQUENCY_MHZ - BANDWIDTH_KHZ / 2000.0f >= BAND_MIN_MHZ &&
                  FREQUENCY_MHZ + BANDWIDTH_KHZ / 2000.0f <= BAND_MAX_MHZ,
              "LoRa channel must lie entirely within 865-868 MHz");
static_assert(BANDWIDTH_KHZ <= MAX_BANDWIDTH_KHZ, "bandwidth exceeds 200 kHz limit");
static_assert(TX_POWER_MAX_DBM <= PROTOTYPE_TX_POWER_CEILING_DBM, "TX power above prototype ceiling");
static_assert(TX_POWER_MIN_DBM >= -9 && TX_POWER_MIN_DBM <= TX_POWER_MAX_DBM, "bad APC range");
static_assert(TX_POWER_INITIAL_DBM >= TX_POWER_MIN_DBM && TX_POWER_INITIAL_DBM <= TX_POWER_MAX_DBM,
              "initial power outside APC range");
static_assert(DUTY_CYCLE_ENFORCED_PERMILLE <= DUTY_CYCLE_REGULATORY_PERMILLE,
              "firmware duty-cycle limit must not exceed the regulatory limit");
static_assert(PING_JITTER_MS < PING_INTERVAL_MS / 2, "jitter too large for interval");
static_assert(SPREADING_FACTOR >= 7 && SPREADING_FACTOR <= 12, "SF must be 7..12");
static_assert(CODING_RATE_DENOM >= 5 && CODING_RATE_DENOM <= 8, "CR must be 4/5..4/8");
static_assert(CAD_SYMBOLS == 1 || CAD_SYMBOLS == 2 || CAD_SYMBOLS == 4 || CAD_SYMBOLS == 8 || CAD_SYMBOLS == 16,
              "SX126x CAD supports 1, 2, 4, 8 or 16 symbols");

}  // namespace drivelink::radio_config
