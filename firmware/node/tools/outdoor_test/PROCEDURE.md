# Outdoor test procedure (scenarios A–E)

Do the checklist first (`CHECKLIST.md`). Distances are **checkpoints to measure, not range
targets**. The tool never raises TX power: the existing adaptive power control chooses a conducted
power inside −9…0 dBm, and each frame's actual value is logged.

Rules for every scenario
* One scenario per run: `python tools/outdoor_test/run_test.py start <A|B|C|D|E> [options]`.
* Same antenna height and orientation at both ends unless the scenario says otherwise.
* Stay still during a dwell. Note anyone/anything that crosses the path.
* Leave at least an hour between long runs (airtime budget). Do not reboot/reflash boards to
  "reset" the duty-cycle counter.
* If the link is lost (OLED shows LOST) keep the dwell going; the loss and the reconnection are
  data. If the boards never connect at a checkpoint, record that — a segment with no data is
  reported as `NO DATA`, not as 0%.
* End a session early with `q` at a prompt or Ctrl-C: both boards are disarmed.

## A — Baseline (≈ 5 min)
1. Boards 2–5 m apart, antennas vertical, same height, nobody between them.
2. `run_test.py start A --distance 3` (use the real distance).
3. Enter site/weather/antenna details. Let the 300 s dwell run.
4. Expect connection within a minute or two (a PING every ~10 s each way). Record anything odd.
Result: RSSI, SNR, delivery and latency at short range, to compare with the indoor figures
(about −65 dBm, 12 dB, 38/40 chat, 111–191 ms).

## B — Increasing distance (≈ 30 min + walking)
1. `run_test.py start B` (checkpoints 5, 10, 20, 30, 50, 75, 100, 150, 200 m; 200 m is optional — answer `s` to skip).
   Longer dwell for better statistics: `--dwell 300`.
2. Keep Node A fixed. Carry Node B to each checkpoint along one line. Measure with the tape/rangefinder;
   type the real distance if it differs from the plan.
3. At each checkpoint: antennas vertical, same height as at A, hold still for the dwell.
4. Note obstructions (parked cars, walls) in the prompts.
Do not go beyond a point where you lose sight of the other person or leave the permitted area.
Result: RSSI/SNR vs distance for both directions, PDR with confidence interval, latency, TX power.

## C — Line of sight vs obstruction (≈ 25 min)
1. Pick **one fixed distance** (for example 30 m). `run_test.py start C --distance 30`.
2. Segments: clear LOS → partial obstruction → building/wall → vegetation → antennas horizontal →
   antennas tilted 45° → clear LOS again.
3. Distance, height and positions stay the same; only the condition changes. Describe each
   obstruction precisely in the prompt (material, thickness, how much of the path).
4. The final LOS repeat is a drift check: if it differs from the first LOS, weather/environment
   changed during the test, and the comparison between conditions is weaker.

## D — Movement (private, controlled area only)
1. Confirm in the tool that this is a **private, controlled area, nobody driving**. Walking pace only,
   no vehicle, no public road.
2. `run_test.py start D`. One person walks away from the fixed node along a straight line, then back.
3. Enter the start distance before and the end distance after each walk. Intermediate distance is not
   logged continuously (no GPS); use timestamps in your notebook if you need more detail.
Result: RSSI/SNR/PDR/latency over time, disconnections and reconnections (time series plot).

## E — Sustained communication (10–30 min)
1. Fix both boards, distance as you like (`--distance METRES`), `--dwell 1200` for 20 min (600–1800 are sensible).
2. Do not touch the boards. Use `--probe-interval 0` for pure heartbeat, otherwise probes are sent every 30 s.
3. Result: heartbeat delivery, loss, link stability, RSSI/SNR variation, airtime share, limiter ppm,
   reconnection events.

## Reading the result
* Compare **intervals**, not just percentages: 9/10 and 90/100 are not equally certain.
* "A hears B" and "B hears A" are separate measurements. A difference is a finding, not an error.
* Do not turn the table into a range claim: antenna gain, height, ground and weather are part of the
  result and are only known if you recorded them.
* Keep the raw folder with the report; it is the evidence.
