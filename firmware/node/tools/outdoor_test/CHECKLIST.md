# Hardware preparation checklist

Print it or keep it open. Write what you actually see; leave `UNKNOWN` if you do not know —
the report shows `UNKNOWN`, it never guesses (especially antenna gain and radiated power).

## Before leaving

- [ ] Regulatory: required permissions and equipment conditions for outdoor transmission **confirmed by you** (open questions: `docs/rf-regulatory-notes.md` §7)
- [ ] Both Heltec WiFi LoRa 32 V3 boards: Node A `C1E2B70C`, Node B `C1E2B358` — labelled with tape/marker "A" and "B"
- [ ] Both boards flashed with the **field** firmware (`pio run -e field -t upload`) and checked once with `run_test.py preflight` (reports "boots DISARMED")
- [ ] Antennas **securely screwed on** to both boards *before* power is applied (never power a LoRa board without its antenna)
- [ ] USB cables: 2 working data cables (not charge-only) + 2 spare
- [ ] Laptop charged, Python 3.10+ with pyserial and matplotlib, repository checked out
- [ ] Portable power for each board: power bank ≥ 5 V / 1 A, charged; spare power bank
- [ ] Tape measure / laser rangefinder / known marked distances (5, 10, 20, 30, 50, 75, 100, 150, 200 m); phone GPS as a cross-check only
- [ ] Notebook + pen (weather, obstructions, what passed between the boards, times)
- [ ] Something to hold the antennas upright at a fixed height (tripod, stick, bottle crate) so height and orientation are repeatable
- [ ] Compass or reference marks for antenna orientation
- [ ] Sunshade for the laptop; the OLED is readable at maximum contrast but shade helps

## At the site (before typing ARM)

- [ ] Private / controlled area, no public road, nobody driving, nothing connected to a vehicle
- [ ] Both boards plugged into the laptop, `python tools/outdoor_test/run_test.py preflight` says **READY**
- [ ] OLED on both boards shows `STBY` (disarmed) and the right node ID
- [ ] Battery / power-bank status noted below

## Record sheet (copy per test; the tool also asks for these)

| | Node A (`C1E2B70C`) | Node B (`C1E2B358`) |
|---|---|---|
| Antenna type / model | | |
| Antenna gain (dBi) — only if known, else UNKNOWN | | |
| Cable / adapter between board and antenna | | |
| Mounting height above ground (m) | | |
| Orientation (vertical / horizontal / tilted°, facing which way) | | |
| Power source (laptop USB / power bank model) | | |
| Battery / power-bank level at start | | |
| Board position notes (on a post, in hand, on the ground) | | |

| Site | |
|---|---|
| Location name / coordinates | |
| Weather (sky, rain, humidity), temperature (°C), wind | |
| Terrain and surroundings (open field, buildings, trees, metal fences, cars) | |
| How distances are measured | |
| Known nearby interferers (other 868 MHz devices, Wi-Fi mast, power lines) | |
| Operator | |

Per checkpoint notes (distance actually measured, obstruction description, anything that crossed the
path, time): use the prompts of the tool, and your notebook for anything else.

## After the test

- [ ] `/disarm` acknowledged for both boards (the tool prints a warning if not; if it did, power the board off)
- [ ] Report generated in `data/outdoor/reports/<test_id>/`, raw data copied somewhere safe
- [ ] Battery levels at end noted
