# DriveLink outdoor field test

Everything needed to take the two boards outdoors and measure the link, prepared **without
hardware**. Status of this package: *software prepared and unit-tested on the host; not yet
validated on the boards* (see "What is and is not verified").

> **Regulatory.** Successful indoor testing does not show that outdoor transmission is lawful.
> The Indian equipment-approval and possession-authorisation questions are open
> (`docs/rf-regulatory-notes.md` §7). Transmit outdoors only after you have confirmed the
> required permissions and equipment conditions. The 2.0% firmware airtime cap and the 0 dBm
> conducted ceiling are engineering limits, **not** proof of compliance. Antenna gain and radiated
> power are unknown unless you measure and record them. Never connect a board to vehicle controls
> or run a test on a public road.

## What is in the box

| Path | Purpose |
|---|---|
| `platformio.ini` env `field` | Field firmware. Same RF settings as the default build. Boots **silent** (disarmed). |
| `src/field/`, `src/app/field_runtime.*` | Tx gate, loss/connection trackers, FT/FS/FI log formats, OLED text |
| `tools/outdoor_test/run_test.py` | `preflight`, `plan`, `start` (the one command) |
| `tools/outdoor_test/analyse.py` | raw logs → `events.csv`, `segments.csv`, `summary.json`, `sync.json` |
| `tools/outdoor_test/export_report.py` | analysis + plots + `report.md` / `report.html` |
| `tools/outdoor_test/STANDALONE.md` | power-bank operation: env `standalone`, PRG arming, OLED, RAM log |
| `tools/outdoor_test/import_dump.py` | export a standalone board's RAM log over USB and feed it to the analysis |
| `tools/outdoor_test/CHECKLIST.md` | hardware preparation + antenna record sheet |
| `tools/outdoor_test/PROCEDURE.md` | step-by-step tests A–E |
| `data/outdoor/{raw,processed,reports}/` | one sub-folder per test ID |

## How the field firmware behaves

* **Boots DISARMED.** It listens, logs and shows the OLED, but the radio never transmits
  (`src/field/tx_gate.h` refuses every send) until the PC sends `/arm`. A reset or brown-out
  returns it to silent. `RF_TX_ENABLED`, `SETTINGS_APPROVED`, the 0 dBm ceiling, APC and the 2.0%
  duty limiter are untouched and still apply on top of the arm gate.
* **Heartbeat** = the existing PING/PONG exchange (every 10 s ± 1 s). No new wire format, so the
  default firmware and the field firmware interoperate.
* **Serial commands** (typed or sent by the tools): `/info` (identity + configuration, no TX),
  `/arm`, `/disarm`, `/field` (print a summary now), `/stats` (existing counters), any other line
  is sent as a reliable TEXT message (only while armed).
* **Log lines** (115200 baud):
  * `FT,…` one CSV row per event: board_ms, node, peer, kind, type, seq, dir, RSSI, SNR, TX dBm,
    measured and calculated airtime, latency, status. **Empty field = not measured** (never 0).
    Statuses: `OK`, `DUP`, `TOO_OLD`, `CRC_ERR`, `HDR_ERR`, `MALFORMED:*`, `TX`, `RETRY`,
    `DELIVERED`, `DROPPED:*`, `GATED` (refused because disarmed), `CONNECTED/LOST/NOPEERS`, `ARMED/DISARMED`.
  * `FS key=value …` every 5 s: state, quality estimate, counters, PDR, RSSI/SNR in and out, TX power,
    airtime, duty-limiter ppm, noise floor, loss events, reconnects, outage time.
  * `FI key=value …` identity and configuration (answer to `/info`, printed at boot).
  * `FC …` acknowledgement of `/arm` / `/disarm`.
* **Independent measurements.** Each board logs only what *it* measured: A's RX rows are "A hears
  B", B's are "B hears A". Nothing assumes the two RSSI values are equal.
* **Link quality** is an *estimate*: the worse of the RSSI/SNR margin class and the delivery-ratio
  class (`include/config/field_config.h`). It is a label for the OLED, not a measurement.
* **OLED** (maximum contrast, bold RSSI/SNR line, drawn in RAM and sent one page per loop pass as
  before): version, node, peer, state, RSSI, SNR, TX power, quality, TX/RX counts, PDR, lost frames,
  reconnects, duty usage.

## Software checks (no hardware needed)

```bash
# Python tools (83 tests)
python -m unittest discover -s tools/outdoor_test/tests -t tools/outdoor_test

# Firmware logic on the host (147 tests; from Git Bash put ucrt64 first on PATH)
export PATH="/c/msys64/ucrt64/bin:$PATH"
python -m platformio test -e native

# Both firmware images compile (build only, nothing is flashed)
python -m platformio run -e field
python -m platformio run -e drivelink

# Look at a scenario without any hardware
python tools/outdoor_test/run_test.py plan B
python tools/outdoor_test/run_test.py plan C --distance 30
```

Requirements: Python 3.10+, `pyserial`, `matplotlib` (already installed here).

## When you are ready for hardware

1. **Flash the field firmware to both boards — a deliberate step, not done automatically.**
   Nothing in these tools flashes. Do it yourself, one board at a time, with only that board
   plugged in:
   ```bash
   python -m platformio run -e field -t upload --upload-port COMx
   ```
   Re-flashing or resetting a board clears its on-board duty-cycle window (decision D-030), but the
   regulation counts real airtime. Do not reflash between runs to "reset" the limiter.
2. Go through `CHECKLIST.md`, plug **both** boards in.
3. Run the one command (for example scenario B):
   ```bash
   python tools/outdoor_test/run_test.py start B
   ```
   It will, in order:
   1. list the USB serial ports and probe each with `/info` + `/stats` (no RF; DTR/RTS are not
      toggled, so the boards are not reset). It never picks a port by guess, and never assumes
      COM4/COM5;
   2. identify the boards by **node ID** (C1E2B70C = A, C1E2B358 = B);
   3. check firmware version, field build, radio ready, configuration against `radio_config.h` *and*
      the indoor baseline, the safeguards (TX ceiling, band, bandwidth, 2% cap, approval flag), and that
      both boards are still **disarmed**;
   4. print the preflight summary. If a board is missing it names it and stops in **WAITING**
      (exit code 2); if something is wrong it stops in **BLOCKED**. Nothing was transmitted;
   5. ask for session details (site, weather, antennas… blank = `UNKNOWN`, nothing is guessed);
   6. show the regulatory notice and wait for you to type exactly `ARM`. Anything else cancels;
   7. send `/arm`, require both boards to acknowledge, then walk you through the checkpoints, logging
      raw data with PC timestamps; `/disarm` is always sent at the end — also on Ctrl-C, on an error and
      when a cable is pulled;
   8. run the analysis and write the report.

   Useful options: `--wait 120` (re-check for missing boards for up to 120 s; never indefinite),
   `--ports COM7 COM4` (examine only these ports), `--all-ports`, `--dwell SECONDS`,
   `--probe-interval 30` (see below), `--meta session.json` (details from a file),
   `--distances 5 10 20` (override checkpoints).

   To check the boards without ever arming:
   ```bash
   python tools/outdoor_test/run_test.py preflight
   ```
4. Re-analyse or regenerate a report at any time from the raw logs:
   ```bash
   python tools/outdoor_test/analyse.py OT-20261111-153012-B-ab12
   python tools/outdoor_test/export_report.py OT-20261111-153012-B-ab12
   ```

## Airtime and probes

PING+PONG costs each board about 1.2% of airtime (1.4% as the limiter charges it) against the 2.0%
cap, so the margin is small. During a segment the tool sends one short TEXT probe every
`--probe-interval` seconds (default 30), alternating between boards, to get ACK-latency samples.
Probes are skipped automatically while any board's limiter reading is above 1.5%, and the firmware
limiter still defers or refuses anything beyond 2.0%. Use `--probe-interval 0` for heartbeat-only.
Keep at least an hour between long runs, and do not run B and E back to back.

Latency definitions: **round trip** = PING sent → matching PONG received at the pinging node
(~one every 10 s per node); **ACK** = first transmission of a probe TEXT → its ACK. One-way
latency is not reported as a measurement because the boards' clocks are unrelated (the clock offset
estimate in `sync.json` is a cross-check only).

## Data layout

```
data/outdoor/raw/<test_id>/        A.log B.log  (PC epoch seconds <TAB> serial line, '#HOST>' = what the PC sent)
                                   markers.jsonl (segment start/end, notes, arm/disarm)  meta.json
data/outdoor/processed/<test_id>/  events.csv segments.csv summary.json sync.json
data/outdoor/reports/<test_id>/    report.md report.html *.png
```

`events.csv` columns: test_id, host_utc, host_epoch, board_ms, t_ref_ms (A's clock, empty if
unsynced), role, node_id, peer_id, peer_source (`logged` or `inferred_two_node`), kind, packet_type,
seq, direction, rssi_dbm, snr_db, tx_power_dbm, airtime_meas_us, airtime_calc_us, latency_ms,
status, scenario, condition, distance_m, segment_id. Test IDs look like
`OT-YYYYMMDD-HHMMSS-<scenario>-<4 hex>`.

How the two logs are joined: frames are matched by **sequence number** (A's TX row with B's RX row
that names A as sender), which gives delivery without any clock. The boards' `millis()` clocks are
then related with a two-way offset estimate (needs ≥3 matched frames each way); otherwise the
rows are marked unsynced. PC receive time is only used to assign rows to checkpoints (±1.5 s).

## What is and is not verified

| Item | State |
|---|---|
| Field logic (gate, loss, reconnect, quality, line formats, OLED text) | host-tested (23 tests) |
| Existing firmware tests | 102 of 102 still pass |
| `field` and `drivelink` images compile | yes (build only) |
| Parsing, preflight (fake serial), session/arming/disarming, analysis, plots, report | host-tested with **synthetic** data and fake serial ports (83 tests) |
| Anything on the real boards (flashing, serial output, FT/FS format on hardware, arm/disarm, OLED layout, USB port behaviour, loss tracking with real RF) | **not verified — needs the two boards** |
| Regulatory permission, antenna gain, radiated power | **unresolved / unknown** |

Synthetic test data lives only in `tools/outdoor_test/tests/synth.py` and temporary folders; it is
never written to `data/outdoor`.
