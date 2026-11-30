# Engineering decision log

Format: ID · date · status · decision · reason. Status is one of PROVISIONAL, DECIDED
or SUPERSEDED.

### D-001 · 2026-11-05 · PROVISIONAL: treat the target as Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262)
The listing photos and pinout image show a Heltec V3, but the listing text says
ESP32/SX1278. The probe firmware is built for that target. If `esptool chip_id` reports
a non-S3 chip, the probe will not flash, and this decision is overturned.

Update 2026-11-05: board 1 confirmed as ESP32-S3 with 8 MB flash and an SX126x radio, with
OLED at 0x3C (see `hardware-notes.md` §0). The RF band is still unverified.

### D-002 · 2026-11-05 · DECIDED: no RF transmission until the RF gate passes
See `rf-regulatory-notes.md` §4. The Phase 0 firmware contains no transmit path.

### D-003 · 2026-11-05 · DECIDED: Phase 0 radio probe uses raw SPI, not RadioLib
Reading the SX126x version-string register needs only reset, wait-for-BUSY and one SPI
read. Doing this by hand avoids committing to a radio library before we know the chip.
RadioLib remains the likely Phase 1 choice, since it supports both SX126x and SX127x.

### D-004 · 2026-11-05 · PROVISIONAL: PlatformIO + Arduino, platform version pinned
`espressif32@6.9.0` (Arduino core 2.0.x) with the `heltec_wifi_lora_32_V3` board definition.
The version is pinned so that both boards and later rebuilds use the same toolchain.

### D-005 · 2026-11-05 · OPEN: source of the node ID
Candidate: the lower 4 bytes of the factory base MAC, which the probe prints. Open
questions: collision risk across a fleet, privacy (a stable ID makes vehicles trackable),
and how it relates to the cryptographic identity planned for Phase 3.

### D-006 · 2026-11-05 · DECIDED: U8g2 starts the I2C bus before any other Wire use
With espressif32@6.9.0 (Arduino core 2.0.x), calling `oled.begin()` after `Wire.begin(17, 18)`
logs "Bus already started in Master Mode" and then hangs forever (no watchdog reset).
Letting U8g2 begin the bus first, and only then using `Wire` directly, works. The root
cause inside U8g2/core has not been investigated. Revisit this if the OLED library changes.

### D-007 · 2026-11-05 · DECIDED: one image; role A/B from a node-ID table
`include/config/node_roles.h` maps the measured node IDs to roles. This removes the risk
of flashing the wrong per-node build. An unknown board boots as role `?` and says so on
serial. Roles are a bench label only: the protocol identifies nodes by node ID.

### D-008 · 2026-11-05 · DECIDED: all RF settings in `radio_config.h`, with a double gate
TX needs `SETTINGS_APPROVED` and `RF_TX_ENABLED` both true. `static_assert`s enforce this,
plus 865–867 MHz channel edges, ≤200 kHz BW and a 0 dBm bench cap. Verified: setting
TX on without approval fails the build.

### D-009 · 2026-11-05 · DECIDED: C++17, pinned dependencies, warnings on for project code
`-std=gnu++17` (GCC 8.4), U8g2 pinned to 2.36.18, `-Wall -Wextra` for `src/` only.
Module headers live beside their `.cpp` in `src/<module>/`. `include/` holds only
project-wide config and version headers.

### D-010 · 2026-11-05 · DECIDED: `Transport` interface between protocol and radio
`src/transport/transport.h` carries opaque frames (≤255 B) plus optional link quality.
`send()` returning Ok means "handed to the medium", never "delivered". Frames that fail
the transport's own CRC are counted, never passed up. The DriveLink protocol code will
depend only on this interface. RadioLib appears only in `lora_transport.cpp`.

### D-011 · 2026-11-05 · SUPERSEDED by D-022: no transmit code exists until settings are approved
Until approval, `LoraTransport::send()` contains no radio call, and a `static_assert`
fails the build if `RF_TX_ENABLED` is set before the P1.3 transmit path is written. Project
code was grepped to confirm it has no transmit calls. RadioLib 7.8.1 is pinned.

### D-012 · 2026-11-05 · DECIDED: v0.1 header is 16 bytes plus a 2-byte CRC; maximum packet 64 B
Changes from the handoff proposal:
- **flags byte added**, so later features (ack request, auth tag present) don't force a
  version bump. It is strict in v0.1, so any set bit is rejected.
- **CRC-16 trailer added.** The protocol must not rely on the transport's integrity check.
- **timestamp defined as sender uptime (ms)**, not wall-clock time. That allows RTT
  without clock synchronisation.
- Big-endian throughout. There is no destination field: radio is broadcast, so answers
  name their target in the payload (as PONG does).
See `docs/protocol-v0.2.md` (v0.1 superseded by D-025).

### D-013 · 2026-11-05 · DECIDED: Phase 1 uses PING/PONG diagnostics, not HELLO
HELLO/HEARTBEAT semantics (capabilities, peer table) belong to Phase 2, and their code
ranges are reserved. PONG echoes the responder's RSSI/SNR, so both link directions are visible.

### D-014 · 2026-11-05 · DECIDED: duplicate filter with uptime-based restart detection
A 32-packet window per sender, with 60 s state expiry. The first design accepted any older
timestamp as a restart. Writing tests showed that this lets a delayed old packet reset the
filter, so restart now requires uptime ≤ elapsed time since the newest packet. Senders
must start `seq` at a random value each boot (to be implemented with the TX path).
Unauthenticated: replay protection is Phase 3.

### D-015 · 2026-11-05 · DECIDED: host unit tests with MSYS2 g++ (UCRT64)
`pio test -e native` with `C:\msys64\ucrt64\bin` on PATH. Note: MSYS2's own python.exe
then shadows the system one, so invoke PlatformIO with the full path of the system Python.
At this point 32 tests pass. A mutation check (little-endian seq) caught 2 failures, as expected.

### D-016 · 2026-11-05 · DECIDED: design to G.S.R. 853(E) Table II
G.S.R. 853(E) (2021) supersedes the 2005 865-867 MHz rules (GSR 564(E)) relied on earlier. Table II
("tracking, tracing and data acquisition", including collision avoidance) is the closest fit.
Its conditions: <= 500 mW e.r.p., APC required, duty <= 2.5%, <= 200 kHz. Table I would require FHSS.
`radio_config.h` asserts the Table II envelope. The classification is ours, not official (Q-RF-6).

### D-017 · 2026-11-05 · DECIDED: closed-loop APC driven by the peer's reports
APC acts on how the peer hears us (RSSI/SNR echoed in PONG), once per ping cycle:
- it serves the weakest peer
- 10 dB target margin, +/-3 dB hysteresis, steps of at most 3 dB
- never reduces while a peer is missing, and resets to the ceiling on link loss

Range is -9...0 dBm conducted. A fixed 0 dBm is explicitly *not* APC. 0 dBm is only the configurable ceiling.

### D-018 · 2026-11-05 · DECIDED: ping interval 10 s +/- 1 s; duty limit 2.0% enforced (2.5% regulatory)
The two-node load is 123.392 ms per interval: 1.234% nominal, 1.371% worst case, 1.237% in a 1 h
simulation. A rolling 1 h limiter (61 one-minute slices, over-counts) refuses any transmission
that would exceed 2.0%. A compile-time check fails the build if the plan can't meet the limit.
Tobs = 1 h is an assumption (Q-RF-9). PING/PONG doesn't scale beyond one peer, so Phase 2 needs
broadcast heartbeats.

### D-019 · 2026-11-05 · DECIDED: airtime from the datasheet formula, cross-checked against RadioLib
`loraAirtimeUs()` is constexpr, so budgets are checked at compile time. At boot each board
compares PING/PONG/ACK/MAX against `SX126x::getTimeOnAir()`: all MATCH. The radio driver and the
budget share one `CONFIGURED_MODULATION`.

### D-020 · 2026-11-05 · DECIDED: P1.4 link logic runs on hardware with TX gated
LinkManager, PeerTable, PowerControl and DutyCycleLimiter are pure C++. There are 60 host tests,
including two simulated nodes over a fake channel; a mutation check (broken PONG matching) failed
3 tests, as expected. On the boards every PING attempt is refused by the RF gate, which is logged,
consumes no sequence number and counts no loss. `LoraTransport::setTxPowerDbm` only records the
APC value: it is applied to the radio by the P1.5 transmit path.

### D-021 · 2026-11-05 · OPEN: possession authorisation under G.S.R. 592(E) (2026)
No rule 10 exemption explicitly covers bench R&D boards. Routes: rule 10(c)/(d), if the
G.S.R. 853(E) exemption counts under the 2023 Act (legal question), or a rule 4(1)(b)
testing/demonstration authorisation. No exemption assumed; TX stays disabled
(`rf-regulatory-notes.md` section 5).

### D-022 · 2026-11-07 · DECIDED: settings approved and RF transmit enabled for bench testing
The project owner approved the Q-RF-5 settings: 866.0 MHz, 125 kHz, SF7, CR 4/5, APC
−9…0 dBm conducted, ping 10 s ± 1 s, ≤ 2.0% duty enforced. They chose to enable TX with
Q-RF-4 (type approval), Q-RF-6…9 and D-021 / Q-RF-10 (possession authorisation) **still
open**, accepting those as their call. `SETTINGS_APPROVED` and `RF_TX_ENABLED` are now
`true`. Supersedes D-011 (no transmit code until approval). The bench rules in
`rf-regulatory-notes.md` §6 apply: antennas attached, lowest power, APC active.

### D-023 · 2026-11-07 · DECIDED: the duty limiter charges an 8 ms TX overhead per frame
Measured on both boards, `transmit()` takes 6.9–7.0 ms longer than the datasheet airtime
(PING 58.34–58.38 ms vs 51.456 ms; PONG 78.88–78.92 ms vs 71.936 ms). Without an
instrument we cannot tell how much of that radiates, so the limiter charges all of it,
rounded up to 8 ms (`TX_OVERHEAD_ALLOWANCE_US`). The two-node worst case as charged is
1.549%, still under the 2.0% enforced limit (build-time `static_assert`).

### D-024 · 2026-11-07 · DECIDED: TEXT (0x72) test message for bench chat
A free-text diagnostic type, for testing only. A line typed on a board's serial port (≤ 46 bytes) is
sent as one TEXT frame, without reply or retry, through the same duty-cycle limiter and APC as
every other frame. The receiver logs it as `CHAT` and shows the last two messages on OLED rows 6–7.
PING/PONG is unchanged. Bench check: 6/6 messages delivered, about 0.1 s each.

### D-025 · 2026-11-08 · DECIDED: protocol v0.2 adds ACK (0x04) and the ACK_REQUESTED flag
Flag bit 0 = ACK_REQUESTED, allowed only on TEXT. An ACK (8-byte payload: acked sender_id,
acked seq, RSSI, SNR) is never acknowledged. A retransmission is byte-identical (same seq and
timestamp), so the duplicate filter recognises it. The version byte becomes 0x02, and v0.1
frames are rejected as UNSUPPORTED_VERSION. The 64-byte limit is kept: the ACK is 26 bytes,
the same airtime as 24 bytes. Spec: `docs/protocol-v0.2.md` (replaces protocol-v0.1.md).

### D-026 · 2026-11-08 · DECIDED: CSMA with CAD, random backoff, and a 12 ms slot from measurement
- Before every attempt: 0..7 slots of random backoff, then a busy check, then a 4-symbol CAD
  (RadioLib `startChannelScan`, exit mode CAD_GOTO_RX).
- Busy check = a reception is in progress (latched HEADER_VALID / PREAMBLE_DETECTED). In that
  case CAD is skipped, because it would abort the reception.
- Busy → the window doubles (to 64 slots).
- Measured: CAD 4.6 ms; CAD-free → RF on 6.3 ms (RadioLib SetTx + PA ramp 5.4 ms). Checks less
  than ~8.4 ms apart cannot see each other, so slot = 12 ms. CAD is a receive operation; no
  RF emission parameter changed.
- The radio driver now keeps the TCXO on in standby (`RADIO_STANDBY_XOSC`, RadioLib
  `setStandbyXOSC`). Without it, every transition paid a 5 ms TCXO restart (CAD measured
  9.8 ms).
- CAD is not treated as collision-free. Residual collisions are measured and recovered by
  ARQ (D-027).

### D-027 · 2026-11-08 · DECIDED: stop-and-wait ARQ for TEXT; two-node scope
- ACK timeout 160 ms (checked against the ACK path by a `static_assert`).
- Retry k waits uniform[20, 200·2^(k−1)] ms. At most 3 retries, within the TEXT TTL of 10 s.
- The receiver ACKs 10 ms after the frame, ahead of all other traffic. It re-ACKs duplicates
  but delivers each message once.
- While awaiting an ACK, the sender sends only ACKs.
- There is no destination address, so every receiver ACKs. This is only valid for two nodes.
  Multi-node unicast needs addressing (Phase 2).

### D-028 · 2026-11-08 · DECIDED: priority classes with TTL and bounded priority inversion
- Classes: CONTROL (ACK) > ALERT > INTENT > TELEMETRY > HEARTBEAT (PING/PONG) > TEXT/DEBUG.
- TTLs: 0.3 / 2 / 1 / 2 / 1.5 / 10 s. Stale frames are dropped and counted, never sent late.
  A newer PONG to the same pinger supersedes an unsent one.
- Inversion bounds: a frame does not start if a better one would become ready before it ends;
  a frame in backoff is preempted; a full queue evicts only for a strictly better class.
- So a high-priority frame waits at most one frame already on air, plus the remainder of an
  ACK window.
- ALERT, INTENT and TELEMETRY have policies but no wire types yet (Phase 4).

### D-029 · 2026-11-08 · DECIDED: non-blocking radio state machine and main loop
- The transport API is now asynchronous: `startSend`/`pollSend`,
  `startChannelCheck`/`pollChannelCheck`. The LoRa transport runs RX / CAD / CAD_RX / ARMED / TX.
- Main loop per iteration: radio first, ≤ 64 serial bytes, one OLED page (4.2 ms max), and a
  4 KB serial TX buffer.
- Measured worst loop iteration: 11 ms. Before, `transmit()` blocked for 58–125 ms.

### D-030 · 2026-11-08 · OPEN: the duty-cycle limiter forgets everything on reset
- Reflashing or resetting a board clears the rolling 1 h window. The P1.6 bench was sized by
  hand: ≈ 1.84% on-air (≈ 2.0% as charged) over the rolling hour (`bench-p16-reliability.md`).
- Until the window persists across resets (RTC memory or NVS), do not reflash and retest
  within an hour of a TEXT-heavy run.
- Sustainable TEXT rate at 2.0%, on top of PING/PONG: ≈ 0.03–0.04 msg/s per node.

### D-031 · 2026-11-11 · DECIDED: outdoor field-test mode (separate build, boots silent)
- New PlatformIO env `field` (`-DDRIVELINK_FIELD_TEST=1`). Same `radio_config.h`, MAC, APC and
  2.0% limiter as the default build; the default `drivelink` image is unchanged.
- The field image boots **DISARMED**: a `TxGate` wrapper in front of the transport refuses every
  send until the PC sends `/arm`. It cannot override `RF_TX_ENABLED`, the 0 dBm ceiling or the
  duty limiter. A reset returns it to silent. `DRIVELINK_FIELD_AUTOARM` (default 0) is the only way
  to remove the wait for the PC, and is a decision for the project owner.
- No new wire format: the heartbeat is the existing PING/PONG. Machine-readable `FT` (events),
  `FS` (5 s summary) and `FI` (identity/config) lines are added on serial.
- Per-direction measurements are independent. Delivery is computed by matching frames by sequence
  number across the two boards' logs; clocks are related by a two-way offset estimate.
- Host tooling (`tools/outdoor_test/`) identifies boards by node ID, never by COM port, waits for an
  explicit typed `ARM`, and always sends `/disarm` on exit.
- Status: software prepared and host-tested only. Not validated on the boards. The regulatory items
  in `rf-regulatory-notes.md` §7 are still open; the 2.0% cap is an engineering limit, not proof of
  compliance.

### D-032 · 2026-11-11 · DECIDED: standalone field firmware with local PRG arming and a RAM log
- Project owner decision: the boards must run from power banks without a laptop and be armed locally.
- New env `standalone` (`-DDRIVELINK_FIELD_LOCAL_ARM=1`) on top of `field`. Boot is always silent. Arming needs
  hold PRG 3 s, release, click within 10 s; not within 10 s of boot; a button held at boot never counts.
  A local session lasts 30 min, or until PRG is held 1.5 s. It opens only the `TxGate`; `RF_TX_ENABLED`, the
  0 dBm ceiling, APC and the 2.0% limiter are untouched. TX power is never raised.
- In field builds the PRG quick-message function is removed (a stray click must not transmit). In `field` PRG is inert.
- Logging is a volatile RAM ring (1200 rows), exported with `/dump` (refused while armed). No flash journal: not
  validated on this hardware. Dumps and the OLED say RAM / persisted=0.
- The PRG sequence replaces the typed `ARM` for standalone runs; it is an operator attestation, not legal compliance.
  Still open: regulatory items (rf-regulatory-notes §7), D-030 (airtime window lost on power-off).
- Not validated on hardware: PRG (GPIO0) behaviour, gesture ergonomics, power-bank behaviour, OLED layout.
