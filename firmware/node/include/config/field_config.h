// Outdoor field-test mode settings (NOT RF settings: those stay in radio_config.h).
//
// The field firmware is a separate PlatformIO environment (`pio run -e field`). It uses the
// SAME radio_config.h, link_config.h and MAC as the default build; it only adds
//   - a boot state in which the radio never transmits ("DISARMED"), left only by an explicit
//     /arm command (src/field/tx_gate.h). Nothing here can raise power, change frequency,
//     relax the duty-cycle limit or bypass RF_TX_ENABLED;
//   - structured serial logging (FT/FS/FI lines, src/field/field_format.h);
//   - the outdoor OLED layout.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef DRIVELINK_FIELD_TEST
#define DRIVELINK_FIELD_TEST 0
#endif

// 1 = the field firmware arms itself after boot (for untethered runs without a laptop).
// Default 0: a board powered on outdoors stays silent until the PC sends /arm.
// Setting it to 1 is a deliberate decision by the project owner; it does not bypass any
// limiter or RF gate, it only removes the "wait for the PC" step.
#ifndef DRIVELINK_FIELD_AUTOARM
#define DRIVELINK_FIELD_AUTOARM 0
#endif

// 1 = the PRG button can arm the radio locally (standalone, no laptop). Default 0: the button then
// does nothing at all. Local arming is a deliberate sequence, never automatic:
//   hold PRG >= LOCAL_ARM_HOLD_MS (not within the first LOCAL_ARM_LOCKOUT_MS after boot, and a button
//   held at boot never counts), release, then CLICK within LOCAL_ARM_CONFIRM_MS. The session ends by
//   itself after LOCAL_ARM_SESSION_MS or when PRG is held LOCAL_DISARM_HOLD_MS. It opens the same
//   TxGate and nothing else: RF_TX_ENABLED, the power ceiling, APC and the duty limiter all still apply.
#ifndef DRIVELINK_FIELD_LOCAL_ARM
#define DRIVELINK_FIELD_LOCAL_ARM 0
#endif

namespace drivelink::field_config {

constexpr bool FIELD_BUILD = DRIVELINK_FIELD_TEST != 0;
constexpr bool AUTOARM = DRIVELINK_FIELD_AUTOARM != 0;
constexpr bool LOCAL_ARM = DRIVELINK_FIELD_LOCAL_ARM != 0;
constexpr const char* FIELD_TAG = "field-1";  // reported in the FI line

constexpr uint32_t SUMMARY_INTERVAL_MS = 5000;  // one FS line per interval

// A frame sequence jump larger than this is a peer reboot (it picks a random start), not loss.
constexpr uint16_t SEQ_RESTART_JUMP = 2000;

// Link-quality estimate (a label for humans, not a measurement). Margin is the APC margin
// (min of SNR and RSSI headroom over the SF7 floor), see PowerControl::marginDb.
constexpr float QUALITY_EXCELLENT_MARGIN_DB = 20.0f;
constexpr float QUALITY_GOOD_MARGIN_DB = 10.0f;
constexpr float QUALITY_MARGINAL_MARGIN_DB = 3.0f;
constexpr uint8_t QUALITY_EXCELLENT_PDR = 95;
constexpr uint8_t QUALITY_GOOD_PDR = 80;
constexpr uint8_t QUALITY_MARGINAL_PDR = 50;

constexpr uint8_t OLED_CONTRAST = 255;  // maximum, for daylight

// Display refresh: the armed screen is animated (slide-in, ripples), the idle one is not.
constexpr uint32_t ARMED_REFRESH_MS = 100;  // 10 frames per second while armed
constexpr uint32_t IDLE_REFRESH_MS = 500;

// ---- Local (PRG) arming, only used when LOCAL_ARM ------------------------------------------
constexpr uint32_t LOCAL_ARM_LOCKOUT_MS = 10000;    // no arming gesture counts this soon after boot
constexpr uint32_t LOCAL_ARM_HOLD_MS = 3000;        // hold to request arming
constexpr uint32_t LOCAL_ARM_CONFIRM_MS = 10000;    // time to click YES after the request
constexpr uint32_t LOCAL_ARM_SESSION_MS = 1800000;  // 30 min, then back to silent
constexpr uint32_t LOCAL_DISARM_HOLD_MS = 1500;     // hold while armed to stop transmitting
constexpr uint32_t LOCAL_CLICK_MAX_MS = 1000;       // a press shorter than this is a click
constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;

// ---- RAM log (lost at reset or power-off; exported with /dump) -----------------------------
constexpr uint16_t LOG_ROWS = 1200;                 // ~43 KB of RAM

// ---- Periodic TEXT message (reliable, ACKed) while armed and CONNECTED ------------------------
// Gives the OLED real application traffic to show on top of the PING/PONG supervision. Payload is
// "<role> n<count> u<uptime_s>s", e.g. "A n7 u315s". Sent only when the link is CONNECTED, one at a
// time. The interval is checked against the duty-cycle budget at compile time (field_runtime.cpp).
constexpr uint32_t MSG_INTERVAL_MS = 45000;         // 0 = no periodic message
constexpr uint32_t MSG_PENDING_TIMEOUT_MS = 20000;  // give up waiting for the MAC outcome after this
constexpr size_t MSG_MAX_PAYLOAD_BYTES = 16;        // upper bound of the payload text, for the budget
// While armed, a PRG click sends "HELLO FROM <role>". At most one per cooldown; the duty-cycle limiter
// still has the last word, so a faster click rate can only be deferred, never exceed the limit.
constexpr uint32_t BUTTON_MSG_COOLDOWN_MS = 5000;

}  // namespace drivelink::field_config
