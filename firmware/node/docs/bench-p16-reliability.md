# P1.6 reliability bench: CAD + backoff + ACK/retry, two nodes, simultaneous traffic

Date: 2026-11-08. Boards: node A `C1E2B70C` (COM4), node B `C1E2B358` (COM7), on the bench a
few cm apart, antennas fitted. RF settings **unchanged** from D-022: 866.0 MHz, 125 kHz, SF7,
CR 4/5, APC −9…0 dBm conducted (it sat at −9 dBm throughout), 2.0% duty enforced.
Firmware: protocol v0.2, stage "P1.6 reliable MAC".

Reproduce: `python tools/bench/bench_p16.py COMa COMb out.json`, then
`python tools/bench/analyse_p16.py out.json`. Raw capture: `tools/bench/captures/2026-11-08_p16_run1.json`.
Simulation: `pio test -e native -f test_mac_load -v` (output: `tools/bench/captures/2026-11-08_sim_sweep.txt`).

**Do not rerun the hardware bench within an hour of a previous run** (see "Airtime" below).

## Method

- The PC writes lines to the boards over USB and timestamps every write and every serial line
  from both boards. **Latency** = PC write → the other board prints `CHAT … <- …`. It includes
  USB serial both ways (a few ms) and the sender's queueing, backoff and CAD.
- **Frame loss / collisions:** every `TX <type> seq <n>` line on one board is matched with an RX
  line (`ACCEPTED` or `REJECTED (DUPLICATE)`) for the same type and seq on the other board within
  ±0.4 s. If there is no match, the frame was lost. It counts as a **collision** if the receiver
  itself had a frame on air overlapping it (by PC time, ±3 ms). Otherwise it is "other":
  typically the receiver was in CAD while the frame's preamble went by.
- Levels:
  - `seq40` repeats the P1.4 baseline pattern: 40 messages, alternating A→B / B→A, sizes
    1/10/23/46 B, 1.2 s apart.
  - `simN` sends 16 pairs. Each time, the PC writes to **both** boards back to back (<1 ms
    apart), every N seconds, 12-byte payloads. This is the worst case for CSMA: both nodes
    become ready in the same millisecond.

## Results on hardware

| Level | Msgs | Delivered | PDR | Dup delivered | Failed | Retries | Latency median / p95 / max (ms) | Frames on air | Lost (collision / other) |
|---|---|---|---|---|---|---|---|---|---|
| seq40 (baseline pattern) | 40 | 40 | **100%** | 0 | 0 | 0 | 190 / 326 / 512 | 104 | 0 |
| sim 4 s | 32 | 32 | **100%** | 0 | 0 | 15 | 505 / 1117 / 1361 | 111 | 15 TEXT (8 / 7) |
| sim 2 s | 32 | 32 | **100%** | 0 | 0 | 10 | 383 / 1027 / 1278 | 94 | 10 TEXT (4 / 6) |
| sim 1 s | 32 | 32 | **100%** | 0 | 0 | 15 | 473 / 1427 / 1522 | 87 | 15 TEXT (5 / 10) |
| sim 0.5 s | 32 | 32 | **100%** | 0 | 0 | 12 | 1135 / 3842 / 4200 | 86 | 12 TEXT (2 / 10) |
| sim 0.25 s (overload) | 32 | 22 | 68.8% | 0 | 6 | 14 | 3233 / 5105 / 5135 | 63 | 15 TEXT + 2 PING (6 / 11) |
| **Total** | **200** | **190** | 95.0% | **0** | 6 | 66 | 475 / 3734 / 5135 | 545 | 69 (25 / 44) |

- **Delivery up to a simultaneous pair every 0.5 s: 168/168 (100%).** Delivered after 1/2/3/4
  tries: 140 / 38 / 11 / 1. The on-device ACK round trip (first TX → ACK) has a median of 176 ms.
- **Duplicates delivered to the application: 0.** No ACK was lost in this run, so the
  re-ACK/suppress path (`dup suppressed`) was not exercised on air. It is covered by host tests
  (`test_lost_ack_causes_retry_and_duplicate_is_suppressed`, `test_retries_are_bounded_and_identical`).
- **The overload level fails gracefully.** At a pair every 0.25 s, the offered load is about
  twice what the channel carries with ACKs. The 8-frame queue filled, and higher-class frames
  (PONG/ACK) **evicted** 5 unsent TEXTs. One more TEXT ran out of retries. Each failure is
  reported (`DROPPED … reason …`), and nothing was delivered twice.
- **Only TEXT frames were lost** below overload. PING, PONG and ACK: 0 lost. There was 1 PONG
  timeout in 6 minutes (seq40), and 2 in the overload level.
- CRC errors 0, header errors 0, TX errors 0, `armedExpired` 0 on both boards.

### Against the P1.4 baseline (38/40)

Same pattern (`seq40`): **40/40 vs 38/40**, and 0 frames lost out of 104 (PING/PONG/TEXT/ACK).
Latency by message size, PC write → peer prints it:

| Size | P1.4 median (delivered) | P1.6 median / max (delivered) |
|---|---|---|
| 1 B (P1.6 sent 5 B, the message tag) | 111 ms (10/10) | 169 / 196 ms (10/10) |
| 10 B | 128 ms (9/10) | 154 / 374 ms (10/10) |
| 23 B | 170 ms (9/10) | 207 / 326 ms (10/10) |
| 46 B | 183 ms (10/10) | 237 / 512 ms (10/10) |

**Latency costs about +40–60 ms per message.** That comes from the initial random backoff
(0–84 ms), the CAD (4.6 ms) and the 6.3 ms CAD-to-RF turnaround. This is the price of not
transmitting blind. The P1.4 losses came from transmitting blind, and P1.5's
fire-and-forget behaviour collapses under simultaneous traffic (simulation below: ≈1% delivered).

## Collision rate and what limits it

Under simultaneous writes (sim 4 s … 0.5 s), **52 of the 180 TEXT transmissions were lost
(29%)**, so 128 messages needed 52 retries (0.41 per message). ARQ recovered all of them.
That is more than the simulation's conservative case (0.31 retries per message). Two mechanisms, both measured:

1. **Same or adjacent slot (true collision): 19 frames.** A CAD that says "free" is not a
   guarantee. The preamble reaches the air 6.3 ms after the CAD ends (0.9 ms SPI staging +
   5.4 ms `SetTx`/PA ramp, measured), and another CAD needs ~2 symbols of it. Checks that start
   less than ~8.4 ms apart both see a free channel; the 12 ms slot only separates *different*
   slots.
2. **The receiver is deaf during its own CAD: 33 frames.** If node B starts a CAD just as node
   A's preamble begins, B's CAD *detects* it (correct: B backs off), but B was not receiving the
   preamble. `CAD_GOTO_RX` is supposed to hand over straight to RX. On these boards **the
   handover delivered only 9 of 52 detected frames** (`cadRxFrames` / `cadRxTimeouts`). Most of
   the time the CAD consumed too much of the 8-symbol preamble for the receiver to synchronise.

In normal traffic neither mechanism matters much, because both need the two nodes to start
within ~10–17 ms of each other. The simulation with independent arrivals at 0.5 msg/s per
node shows 13 retries for 331 messages. Synchronised writes from the PC create exactly that
coincidence, which is why the bench uses them.

**Candidate improvements (not done; each needs its own measurement):**
- **2-symbol CAD** (`CAD_SYMBOLS`, central config). Semtech's AN1200.48 tables list 2 symbols for
  SF7. It would roughly halve the deaf window and leave more preamble for the handover. Its
  detection reliability must be measured first.
- **Use the latched RX preamble detector as the primary channel sense.** The radio already
  listens during the whole backoff. If `PREAMBLE_DETECTED` / `HEADER_VALID` latched during
  it, the channel is busy with no deafness at all. CAD would then only run in the last slot.
  This is implemented as a pre-check today (`rxBusy`, 135 hits in this run) but not yet as the main
  mechanism.
- A larger initial window for TEXT (CW 16) halves the same-slot probability, at +48 ms mean latency.

## Simulation: behaviour under increasing load

`test/test_mac_load`, two nodes on the time-based medium (`test/common/sim_medium.h`) with the
**bench-measured** timings above, PING/PONG underneath, 300 s per point.
- P1.5 = no CAD, no backoff, no ACK.
- P1.6 = this firmware, with no CAD→RX handover (conservative).
- P1.6+ = this firmware, with the handover always working.

The duty limiter is **off** for this sweep, so the MAC is characterised beyond the legal load.
The duty column shows how far beyond.

| Load | P1.5 PDR | P1.6 PDR | P1.6 retries | P1.6 latency p50 / p95 ms | Duty needed |
|---|---|---|---|---|---|
| Poisson 0.05 msg/s/node | 100% | 100% | 0 | 107 / 286 | 1.8% (≈ legal) |
| Poisson 0.1 | 93.0% | 100% | 0 | 119 / 167 | 2.4% |
| Poisson 0.2 | 93.9% | 100% | 1 | 143 / 292 | 4.0% |
| Poisson 0.5 | 90.3% | 100% | 13 | 143 / 452 | 8.4% |
| Poisson 1.0 | 83.3% | 100% | 57 | 167 / 914 | 15.7% |
| Poisson 2.0 | 70.3% | 84.4% | 419 | 2036 / 4740 | 28.9% (saturated) |
| Simultaneous pair / 4 s | **2.0%** | 100% | 47 | 310 / 785 | 5.0% |
| Simultaneous pair / 1 s | 1.0% | 100% | 150 | 310 / 718 | 15.8% |
| Simultaneous pair / 0.5 s | 0.3% | 89.6% (100% with handover) | 492 | 2672 / 4958 | 29.7% |
| Simultaneous pair / 0.25 s | 0.8% | 44.4% | 542 | 3651 / 6175 | 30% (saturated) |

In every row, P1.6 delivered 0 duplicates. The channel saturates at roughly 30% airtime per
node: about 2 × (TEXT + ACK) per pair, plus backoff. Beyond that, delivery degrades,
retries grow, TTLs expire and evictions occur, rather than the MAC collapsing.

**With the real 2.0% limiter**, 0.5 msg/s per node for 15 min needs ~7% duty. The node delivered
until its 72 s hourly budget ran out (901/907 delivered overall), then deferred (79 deferrals),
and 7 TEXTs expired. It never exceeded the limit. **At 2.0% the sustainable TEXT rate on top of
PING/PONG is about 0.03–0.04 msg/s per node** (≈ 21 s of spare airtime per hour ÷ ~150 ms per
TEXT + ACK). Higher rates are bursts that borrow from the hour.

## Airtime and duty cycle accounting

| Level | Duration | On-air A / B | Rate during the level |
|---|---|---|---|
| seq40 | 61 s | 4.26 / 4.26 s | 7.0% |
| sim 4 s | 77 s | 4.15 / 3.91 s | 5.4% / 5.1% |
| sim 2 s | 45 s | 3.42 / 3.29 s | 7.6% / 7.3% |
| sim 1 s | 29 s | 3.33 / 3.23 s | 11.5% / 11.1% |
| sim 0.5 s | 21 s | 3.09 / 3.23 s | 14.7% / 15.4% |
| sim 0.25 s | 17 s | 2.27 / 2.39 s | 13.3% / 14.0% |

"Rate during the level" is a short-window rate. The regulatory and enforced figures apply to
Tobs (assumed 1 h, Q-RF-9).

**Rolling hour 15:41–16:41 (estimate across reboots):**
- PING/PONG at the measured 1.37% for the ~54 min before the final flash: ≈ 44 s.
- Two short smoke tests: ≈ 1 s.
- Everything since the final flash (incl. the bench): 21.1 s (A) / 20.5 s (B).

That is **≈ 66 s ≈ 1.84% on-air**, below the 2.5% regulatory limit. **As charged by the
limiter** (+8 ms per frame), it is ≈ 2.0%, at the enforced limit. The on-board limiter itself
only saw ≈ 0.6%, because **every reflash or reset clears it**. That is a real gap:
- The bench schedule was sized by hand to stay inside the hour.
- Persisting the limiter across resets (RTC memory / NVS) is a follow-up item.

Retries and ACKs are charged like every other frame. Worst case per reliable 64-byte message:
472 ms for the sender (4 attempts) and 247 ms of ACKs for the receiver.

## Non-blocking execution (measured on both boards)

| | Before (P1.5) | P1.6 |
|---|---|---|
| Radio TX | `transmit()` blocked the loop for the whole frame: 58–125 ms measured | polled. The worst remaining stall is RadioLib's `SetTx` BUSY wait, 5.4 ms |
| OLED | full `sendBuffer()` per refresh (not measured; ≈ 8 pages) | 1 page per loop iteration, **4.2 ms max** |
| Serial in | whole input buffer per iteration | ≤ 64 bytes per iteration |
| Serial out | blocking 128-byte UART FIFO | 4 KB TX buffer |
| **Worst loop iteration** | ≥ one full frame on air (58–125 ms) | **11.0 ms (A) / 10.8 ms (B)** over the whole run |
