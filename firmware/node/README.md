# DriveLink Protocol V0.2

A transport-independent vehicle-to-vehicle protocol. The first transport is LoRa,
running between two Heltec WiFi LoRa 32 V3 boards (ESP32-S3 + SX126x, 863–928 MHz variant).
This is a bench prototype only: it is not safety-certified, and it must never be
connected to vehicle controls.

**Current stage: P1.6, reliable two-node link (protocol v0.2).** Every frame goes through a
non-blocking MAC: a priority queue with stale-data expiry, CAD listen-before-talk with random
backoff, the duty-cycle limiter and APC. TEXT messages are acknowledged and retried, and
duplicates are suppressed. On the bench, 190/200 messages were delivered under simultaneous
bidirectional bursts, 100% up to a pair every 0.5 s, with 0 duplicates
(`docs/bench-p16-reliability.md`). RF settings are unchanged from D-022. The regulatory items
that are still open are in `docs/rf-regulatory-notes.md` §7.

Serial: type a line on either board to send it as TEXT. `/stats` prints all counters.

## Outdoor field test

Prepared (software only, host-tested; **not yet run on the boards**): a `field` firmware build that boots
silent and transmits only after the PC sends `/arm`, structured `FT/FS/FI` logging, an outdoor OLED layout,
and `tools/outdoor_test/` (preflight, scenarios A-E, raw logging, analysis, plots, report). Start with
`tools/outdoor_test/README.md`. Outdoor transmission requires the open regulatory items to be settled first.

## Layout

```
platformio.ini                    targets: drivelink (default), hw_probe, native (tests)
include/
  drivelink_version.h             version strings and protocol version byte
  config/radio_config.h           ALL RF settings and the RF_TX_ENABLED gate
  config/link_config.h            PING/PONG timing, MAC slot/backoff, ACK timeout/retries,
                                  priority-class TTLs
  config/node_roles.h             node ID -> role A/B
  hardware/board_config.h         verified pin map
src/
  main.cpp                        composition only
  hal/board.{h,cpp}               power rails, LED, identity
  display/oled_ui.{h,cpp}         status screen (shows "-" for unmeasured values)
  transport/transport.h           transport interface (non-blocking send, optional channel check)
  transport/lora_transport.{h,cpp} SX1262 via RadioLib: RX / CAD / CAD->RX / TX state machine
  protocol/                       wire format codec, PING/PONG and ACK payloads (pure C++)
  link/                           duplicate filter, receive pipeline, peer table, APC,
                                  duty-cycle limiter, airtime budget, tx_queue (priorities),
                                  mac (CSMA + ARQ), link_manager (pure C++)
  transport/lora_airtime.h        constexpr LoRa time-on-air (datasheet formula)
  tools/hw_probe.cpp              Phase 0 probe (never transmits)
test/                             host unit tests; test/common/sim_medium.h = simulated channel
tools/bench/                      hardware bench harness + analyser, archived captures
docs/                             protocol spec, hardware, RF, decisions
```

Planned next (Phase 2): broadcast heartbeats instead of PING/PONG with every peer (it
does not scale beyond one peer, `rf-regulatory-notes.md` §4), and addressing for unicast ACKs.
Open from P1.6: persist the duty-cycle window across resets (D-030), and reduce CAD deafness
(`bench-p16-reliability.md`).

## RF settings and the transmit gate

Everything is in `include/config/radio_config.h`: frequency, bandwidth, SF, CR, preamble,
sync word, CRC, the APC power range (conducted dBm, ceiling 0 dBm) and its tuning, the ping
interval/jitter and the duty-cycle limits. Transmission needs **two** edits there:
`SETTINGS_APPROVED = true` and then `RF_TX_ENABLED = true`. If TX is enabled without
approval, or a value leaves 865–868 MHz / 200 kHz / the 0 dBm ceiling / the duty-cycle budget,
the build fails with a `static_assert` error. Both flags are `true` since 2026-11-07 (D-022).
To stop transmitting, set `RF_TX_ENABLED = false` and reflash both boards.

## Build and flash

Both boards run the same image. Each board picks its role from its own node ID.

```
pio run                                  # build
pio device list                          # find the COM ports
pio run -t upload --upload-port COM4     # flash board on COM4
pio run -t upload --upload-port COM5     # flash board on COM5
pio device monitor -p COM4               # serial diagnostics (Ctrl+C to exit)
```

In VS Code, use the PlatformIO toolbar (✓ build, → upload, 🔌 monitor). With both boards
connected, set the port explicitly, because PlatformIO otherwise uses the first one it finds.

Windows needs the Silicon Labs CP210x VCP driver.

To qualify a new board: `pio run -e hw_probe -t upload --upload-port COMx`, then add its
node ID to `include/config/node_roles.h`.

## Unit tests (no boards needed)

Needs MSYS2 UCRT64 g++ on PATH. Use the system Python, because MSYS2 ships its own:

```
set PATH=C:\msys64\ucrt64\bin;%PATH%
C:\Users\rajsh\AppData\Local\Programs\Python\Python310\python -m platformio test -e native
```

Simulation load sweep (prints a table): `... platformio test -e native -f test_mac_load -v`

## Hardware reliability bench

```
python tools/bench/bench_p16.py COM4 COM7 run.json     # ~6 min; ports in any order
python tools/bench/analyse_p16.py run.json
```
The schedule uses ≈ 21 s of airtime per board. Do not repeat it within an hour (D-030).

## Verified so far
- Both boards: ESP32-S3 with 8 MB flash, SX126x, OLED at 0x3C, LAF 863–928 MHz variant.
- Node A = `C1E2B70C`, node B = `C1E2B358`. Their COM ports change between sessions (most
  recently COM6 = A, COM4 = B), so check with `pio device list`.
- P1.5 on air, 5 minutes: 58/58 frames each way, 0 CRC/TX errors, 100% PDR, RTT 160–340 ms,
  APC settles at −9 dBm, measured duty 1.37% per node.
- P1.6 on air: seq40 baseline pattern 40/40 (P1.4: 38/40); simultaneous bursts 168/168 up to a
  pair every 0.5 s; CAD 4.6 ms; worst loop iteration 11 ms.
