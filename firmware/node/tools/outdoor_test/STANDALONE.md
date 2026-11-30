# Standalone (power bank) operation

Firmware env: `standalone` = the `field` image + local arming with the PRG button.
Build / flash (deliberate step, one board at a time):

```bash
python -m platformio run -e standalone -t upload --upload-port COMx
```

> Regulatory: outdoor transmission still needs the open Indian approval / possession questions settled
> (`docs/rf-regulatory-notes.md` §7). Arming with the button is an operator attestation, nothing more.
> The 2.0% airtime cap and 0 dBm conducted ceiling are engineering limits, not proof of compliance.

## What the board does

| Situation | Behaviour |
|---|---|
| Power on / reset / brown-out | **Silent.** Radio listens only. OLED shows `STBY`. No arming gesture counts for the first 10 s, and a button held at power-up never counts. |
| Armed | Same MAC, APC, 2.0% limiter and power range as always. Both boards ping every ~10 s and answer each other's pings. |
| Session end | After **30 min** the board goes silent again by itself (`SESSION END: radio OFF`). Power cycling also silences it. |

## Arming with PRG (on each board)

1. Hold PRG for **3 s** → OLED: `ARM?` / `RELEASE, THEN CLICK`.
2. Let go, then **click** once (a short press, under 1 s) within **10 s** → `ARMED`, countdown `ARM 29:59` top right.
   Do nothing, or press longer than a click → `ARM TIMEOUT / CANCELLED`, still silent.
3. While armed: **hold PRG 1.5 s** = radio OFF at once. A **short click** = checkpoint **MARK** (no radio action; the
   notice `MARK n` appears). The old quick-message behaviour is removed from the field builds: a stray click cannot transmit.

Arm both boards (within a few seconds of each other is fine; they find each other by their pings).

## What the OLED shows

Row 1 `v0.2 A C1E2B70C` + mode (`STBY / HOLD / ARM? / ARMED` or the countdown). Row 2 peer ID + state
(`LISTENING / CONNECTED / LOST`). Big line: RSSI and SNR of the last frame **we** received, with its age at the right
(`~` before the value and a growing age mean the link is lost and the numbers are old). Next: TX power and quality,
and `O<rssi>/<snr>` = how the **peer** hears **us**. Then TX/RX counts and PDR, `LOSS` (frames never heard), `RC`
(reconnects), `DC` (duty-limiter use). Bottom: notice, else `RAM LOG <rows> UP <uptime>`.

## Logging: what is and is not stored

* Every event is kept in a **RAM ring (1200 rows)**. It is **volatile**: reset or power-off erases it. When it wraps,
  the oldest rows are overwritten (counted). The OLED says `RAM LOG`, never "saved".
* There is **no flash/SD logging** in this build (not validated on this hardware). Do not remove power before exporting.
* Export over USB **after the run, while the board is silent** (the board refuses `/dump` while armed):

```bash
python tools/outdoor_test/import_dump.py capture --port COM5 --out A.dump
python tools/outdoor_test/import_dump.py capture --port COM4 --out B.dump
python tools/outdoor_test/import_dump.py convert --a A.dump --b B.dump --scenario B --segments B-5m:5 B-10m:10
python tools/outdoor_test/export_report.py <test_id printed above>
```

Opening a USB serial port does not reset the board (DTR/RTS are not toggled). Plugging the **laptop USB** in is fine; do
not power-cycle before exporting. Distances come from your notebook, in the order of the MARK pairs (1st click starts
segment 1, 2nd ends it, 3rd starts segment 2 ...). The device has no clock: row times are reconstructed from its uptime
at export (accurate to milliseconds if it did not reset). The report states all of this.

Serial commands (laptop attached): `/info`, `/log` (ring status), `/dump`, `/arm`, `/disarm`, `/field`.

## Limits you must know

* **Airtime window is lost at reset/power-off** (D-030). Swapping a power bank clears the on-board 2% counter while the
  regulation counts real airtime. Keep runs short and do not power-cycle to "make room".
* Power banks that switch off at low current may cut a board that draws little; test your bank before relying on it.
* No battery-level readout (VBAT ADC not validated for this board revision).
