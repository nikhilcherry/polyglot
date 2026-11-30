# RF and regulatory notes (India)

**Gate status: TRANSMIT ENABLED for bench testing since 2026-11-07 (D-022).** The project
owner approved the settings (Q-RF-5) and accepted the open items in section 7, including
the possession question (section 5), as their call. Those items are still unresolved.

These are engineering notes, **not legal advice**. Sections 1 and 5 are based on the
official gazette PDFs (read 2026-11-05). Anything marked *assumption* has not been confirmed.

## 1. Applicable band rule: G.S.R. 853(E), 10 Dec 2021

"Use of Low Power Equipment in the Frequency Band 865-868 MHz for Short Range Devices
(Exemption from Licence) Rules, 2021". Issued under the Indian Telegraph Act 1885 and the
Indian Wireless Telegraphy Act 1933.

**Correction to earlier notes:** G.S.R. 853(E) **supersedes** the 2005 RFID rules (GSR 564(E),
1 W / 4 W ERP / 865–867 MHz). Those figures no longer apply to new equipment.

| Table | Device class | Power | Channel access / occupation | Other | Fits DriveLink? |
|---|---|---|---|---|---|
| I | Non-specific SRD (telemetry, telecommand, alarms, data) | 25 mW e.r.p. | duty cycle ≤ 1% | **FHSS**, ≤ 50 kHz, ≥ 58 hop channels | **No.** LoRa as configured is not FHSS |
| **II** | **Tracking, tracing and data acquisition**, explicitly including "*person detection and collision avoidance*" and data acquisition | **500 mW e.r.p.** | **Adaptive Power Control (APC) required**; duty cycle **≤ 10% for network access points, ≤ 2.5% otherwise** | **≤ 200 kHz** | **Most plausible** |
| III | Wideband data | 25 mW e.r.p. | ≤ 10% NAP / ≤ 2.8% otherwise | > 600 kHz, ≤ 1 MHz | No (125 kHz) |
| IV | RFID interrogators | 2 W e.r.p. | 4 fixed channels, 4 s max continuous transmission | ≤ 200 kHz | No |

Other provisions:
- **Definitions (rule 2):** e.r.p. is the power supplied to the antenna × antenna gain relative
  to a half-wave dipole. Duty cycle is Ton_cum / Tobs on an observation bandwidth Fobs.
  **Tobs is not given a value in the rule.** *Assumption:* Tobs = 1 h, the EN 300 220 default,
  which still has to be verified against the standard's text.
- **Exemption (rule 3):** no licence is needed to "establish, maintain, work, possess or deal
  in" compliant equipment. This is on a non-interference, non-protection, shared basis.
- **Interference (rule 4):** we must relocate, reduce power or stop if we interfere.
- **Equipment type approval (rule 5):** the equipment "shall be type approved", must meet the
  referenced EN (EN 300 220) and must meet safety standards.

**Why DriveLink maps to Table II:** V2V messages are "data acquisition" of vehicle state,
and the stated purpose is conflict/collision avoidance, which Table II lists. Table I would
need frequency hopping. **The classification is our reading, not an official determination**
(Q-RF-6).

## 2. Configuration against Table II

| Requirement | Table II | DriveLink config (`radio_config.h`) | Status |
|---|---|---|---|
| Band | 865–868 MHz | 866.0 MHz ± 62.5 kHz | ✓ (`static_assert`) |
| Bandwidth | ≤ 200 kHz | 125 kHz | ✓ (`static_assert`) |
| Power | ≤ 500 mW e.r.p. (+27 dBm) | ≤ 0 dBm **conducted** prototype ceiling, so e.r.p. ≈ ≤ 1 mW (see §3) | ✓, far below |
| APC | required | closed-loop APC, −9…0 dBm (`src/link/power_control.*`) | Implemented and tested. **Whether a 9 dB range meets the EN's APC definition is unverified** (Q-RF-7) |
| Duty cycle | ≤ 2.5% (not an access point) | enforced at ≤ 2.0% by a rolling 1 h limiter; two-node load 1.234% nominal, 1.371% worst case | ✓ by calculation. To be measured once TX is allowed |

### APC: what is implemented (and what is not)
- **Not APC:** a fixed 0 dBm setting. The firmware does not do this. 0 dBm is only the *ceiling*.
- **Implemented:** each PONG carries the RSSI/SNR at which the peer heard our PING. Once per ping cycle:
  - **Link margin:** computed for every answering peer as min(SNR − (−7.5 dB), RSSI − (−121 dBm)).
  - **Adjustment:** the weakest peer's margin is steered toward 10 dB ± 3 dB, in steps of at most 3 dB.
  - **Unanswered pings:** if any expected peer misses, power is never reduced and is stepped up.
  - **Link loss:** power resets to the ceiling.
  - **Clamp:** output always stays within [−9, 0] dBm.
- In simulation, two bench-distance nodes settle at −9 dBm, while a weak link holds at the 0 dBm
  ceiling (`test/test_link_manager`).
- **Limitations:**
  - The range is only 9 dB (SX1262 minimum −9 dBm, prototype ceiling 0 dBm).
  - The power reported is the *programmed* conducted power, not a measured one.
  - Nothing has been verified on air yet.

## 3. Conducted power vs ERP vs EIRP

| Term | Meaning | Who controls it |
|---|---|---|
| **Conducted power** (P_tx) | RF power delivered at the radio's output pin / antenna connector. **This is what `TX_POWER_*_DBM` and APC set.** | firmware |
| **ERP** (e.r.p.) | P_tx − feedline/connector losses + antenna gain **relative to a half-wave dipole (dBd)**, in the direction of maximum radiation. **This is what G.S.R. 853(E) limits.** | firmware + hardware + antenna |
| **EIRP** | Same, with gain relative to an isotropic radiator (dBi). EIRP = ERP + 2.15 dB. | — |

ERP(dBm) = P_tx(dBm) − L_feed(dB) + G_ant(dBi) − 2.15.

For our boards, 0 dBm conducted gives:
- an IPEX→SMA pigtail with an assumed loss of 0.3–1 dB
- a stubby whip assumed ≤ 2.15 dBi, but **unknown**: unmarked and unmeasured

That puts ERP at about **≤ 0 dBm (≤ 1 mW)**, roughly 27 dB below the Table II limit.

Caveats:
- the SX1262's actual output can differ from the programmed value by a dB or more
- antenna gain is unknown
- **none of this has been measured.** An RF power meter or spectrum analyser would be needed
  to state ERP with confidence.

The firmware enforces conducted power only. ERP compliance depends on the antenna, which
is why the antenna gain (Q-RF-8) matters.

## 4. Airtime and duty cycle (SF7, 125 kHz, CR 4/5, preamble 8, explicit header, CRC on)

The formula is from the SX1261/2 datasheet §6.1.4 (`src/transport/lora_airtime.h`, constexpr). It is
**cross-checked on both boards against RadioLib's `getTimeOnAir()`, and all four packet types match exactly**.

| Packet | Size | Airtime | Notes |
|---|---|---|---|
| PING | 18 B | **51.456 ms** | implemented |
| PONG | 30 B | **71.936 ms** | implemented |
| ACK | 26 B | **61.696 ms** | implemented (P1.6): acked sender_id + seq + RSSI/SNR; same airtime as 24 B |
| MAX | 64 B | **118.016 ms** | largest DriveLink packet |
| Reliable MAX, 3 retries | 4 × 64 B | **472.064 ms** (sender worst case) | implemented (P1.6), plus the receiver's ACK(s): up to 4 × 61.696 = 246.784 ms |

Per node in a two-node network, one PING plus one PONG per interval is 123.392 ms:
- **nominal 10 s interval:** 1.234% → about 44.4 s per hour
- **worst case 9 s** (interval − jitter): 1.371%
- **budget:** regulatory 2.5% (90 s/h); firmware-enforced 2.0% (72 s/h)

The build fails if the worst case exceeds the enforced limit (`src/link/airtime_budget.h`). A
1-hour two-node simulation (`test/test_link_manager`) gives **12,373 ppm = 1.237%** per node.

Scaling warning: with N peers each node sends 1 PING + N PONGs per interval, i.e.
(51.456 + 71.936·N) ms. At the worst-case 9 s interval:
- it exceeds the **2.0% firmware limit at N ≈ 1.8**, so **two peers already exceed it**
- it exceeds the 2.5% regulatory limit at N ≈ 2.4

The limiter would then defer transmissions, causing missed PONGs. **PING/PONG with every peer
does not scale beyond one peer.** Phase 2 must replace it with broadcast heartbeats.

All of the above is **calculated**. Measured figures: section 8 (P1.5) and
`docs/bench-p16-reliability.md` (P1.6).

**Retries, ACKs and channel checks (P1.6).** Every attempt (first transmission, retry, ACK) passes
the duty-cycle limiter before its channel check and is charged when it starts. A refused frame
waits and then expires; it is never sent over budget. CAD (listen before talk) only receives,
so it is not charged. On top of PING/PONG, 2.0% leaves ≈ 21 s of airtime per hour: about
0.03–0.04 TEXT+ACK exchanges per second per node, sustained.

**The limiter forgets on reset (D-030).** Reflashing or resetting clears its 1 h window, so it can
under-count across a reflash. Bench runs are sized by hand until the window persists.

## 5. Possession: Telecommunications (Radio Equipment Possession Authorisation) Rules, 2026

G.S.R. 592(E), 8 July 2026, made under the Telecommunications Act 2023, s.3(1)(c). It is
in force from publication. Applications have been open on the DoT portal since 06.08.2026.

What the text says:
- **Rule 4:** authorisation is for persons who intend to (a) deal in radio equipment
  (manufacture, purchase or import for sale, hire, repair, testing or demonstration), or
  (b) import, purchase or hire radio equipment **only for testing or demonstration**.
  - Eligible: companies/LLPs, licensed businesses, government, and 1965-rules licence holders.
  - Application fee ₹1,000.
  - Authorisation fee ₹10,000/yr for category (a); ₹2,000/yr (min ₹500) for category (b), up to 12 months.
- **Rule 9(2)(a):** testing or demonstration of equipment radiating ≤ 100 mW must not cause
  interference and gets no protection.
- **Rule 10, no authorisation required if the person:**
  - (a) holds a licence/registration/permission under the 1885/1933 Acts, operating under s.3(6)
  - (b) holds another authorisation under the Act
  - (c) holds an exemption under s.3(3) **and** an exemption from assignment under s.4(6)
  - (d) holds an exemption for possession under s.3(4) or s.4(7)
  - (e) has assigned spectrum
  - (f) is an amateur operator
  - (g) possesses equipment taking ≤ 4 SIMs
  - (h) is a telecom subscriber

  None of these may manufacture, sell or hire the equipment.

**Assessment for our two-board bench R&D setup. No exemption is assumed:**
- **No explicit carve-out:** rule 10 has no exemption for "licence-exempt band devices" or "R&D".
- **Possible routes (c) and (d):** G.S.R. 853(E) rule 3 exempts "possess" for compliant 865–868 MHz
  equipment. Whether that 2021 exemption (made under the repealed 1933 Act) now counts as an
  exemption under s.3(3)/3(4)/4(7) of the 2023 Act is **a legal question we cannot answer**. It
  depends on the 2023 Act's savings provisions and any DoT notification under those sections.
- **The equipment-conformity condition may fail:** the G.S.R. 853(E) exemption is for equipment
  "complying with" its tables, and rule 5 requires type approval. If our boards are not
  type-approved for India, the exemption may not cover them at all.
- **Fallback route:** a rule 4(1)(b) testing/demonstration authorisation, about ₹1,000 + ₹500–2,000.
  This needs an eligible applicant (a company such as the user's, or a licensed business),
  make/model/quantity, and a premises address. Our use (two boards, ≤ 1 mW, bench) fits its
  ≤ 100 mW testing conditions.
- Rule 10(g), "≤ 4 SIMs", is plainly aimed at phones. **Do not rely on it.**

**Recommendation:** get a written answer from DoT (portal helpdesk / WPC) or telecom counsel
on whether rule 10(c)/(d) covers possession of these boards. Otherwise apply for a rule
4(1)(b) authorisation before transmitting. Until then, keep TX disabled.

## 6. Bench practice (once transmitting is allowed)

- Never transmit without an antenna or load attached.
- Lowest practical power; boards a few metres apart; APC active.
- Duty cycle enforced in firmware (rolling 1 h, 2.0%), not by convention. Because a reset clears
  the window (D-030), do not reflash and repeat a TEXT-heavy test within the hour; account for
  airtime across reboots by hand (bench scripts report it).
- Listen before talk (CAD + random backoff, P1.6) is used for collision avoidance. It is not a
  requirement of Table II, and it does not relax the duty cycle.
- Log the frequency, power, BW, SF, CR and airtime of every configuration tested.

## 7. Open questions before the first transmission

- ~~Q-RF-1 Fitted RF band~~ **Resolved:** 863–928 MHz (LAF) on both boards.
- ~~Q-RF-2 433 MHz rules~~ No longer relevant.
- ~~Q-RF-3 Operative 865 MHz rule~~ **Resolved:** G.S.R. 853(E) (supersedes GSR 564(E)).
- **Q-RF-4 Equipment type approval** (G.S.R. 853(E) rule 5): do the Heltec V3 boards hold
  Indian ETA? If not, is bench R&D use of non-approved equipment permitted at all?
- ~~**Q-RF-5** Final settings approval~~ **Approved 2026-11-07 (D-022):** 866.0 MHz / 125 kHz / SF7 / CR 4/5 / APC −9…0 dBm /
  10 s ± 1 s / ≤ 2.0% duty.
- **Q-RF-6** Confirm the Table II classification (vs Table I).
- **Q-RF-7** APC requirement details in EN 300 220 (range, response): is −9…0 dBm sufficient?
- **Q-RF-8** Antenna gain/type of the supplied whip, needed for ERP.
- **Q-RF-9** Tobs value: confirm 1 h from EN 300 220.
- **Q-RF-10** Possession authorisation (section 5): exemption under rule 10(c)/(d), or apply
  under rule 4(1)(b)?
- **Q-HW-1** SX1261 vs SX1262 chip marking (`docs/hardware-notes.md`).

## 8. On-air results (P1.5, 2026-11-07, two boards on the bench, 5-minute run)

| Measure | Node A (C1E2B70C) | Node B (C1E2B358) |
|---|---|---|
| Frames sent / received | 58 / 58 | 58 / 58 |
| CRC / header / TX errors | 0 / 0 / 0 | 0 / 0 / 0 |
| PDR (last 16 cycles), PONG timeouts | 100%, 0 | 100%, 0 |
| RTT | 165–329 ms, avg ≈ 269 ms | 160–339 ms, avg ≈ 253 ms |
| RSSI / SNR heard | −52.0 dBm / 12.7 dB | −53.3 dBm / 13.0 dB |
| APC | 0 → −3 → −6 → −9 dBm within ~30 s, then held at the floor | same |
| Measured duty (actual `transmit()` times) | 1.372% | 1.373% |

- **RTT** = PING (≈58 ms) + random PONG delay (20–200 ms) + PONG (≈79 ms), as designed.
- **Measured transmit time** is 6.9–7.0 ms above the datasheet airtime for every frame
  (D-023). The limiter now charges that overhead too.
- **APC:** the bench link has a margin of roughly 60 dB, so APC sits at the −9 dBm floor and
  cannot reach its 10 dB target. A 9 dB reduction moved the received RSSI by only about 6–7 dB
  (−46 → −52/−53 dBm), likely near-field coupling between boards close together. This
  supports Q-RF-7: the −9…0 dBm range is narrow.
- All power figures are **programmed** conducted values. Nothing was measured with an RF meter.

## 9. On-air results (P1.6, 2026-11-08, reliable MAC)

The RF settings are unchanged from D-022. APC held −9 dBm throughout. In 6 minutes of bidirectional
TEXT bursts: 190/200 messages delivered, 100% up to a simultaneous pair every 0.5 s, 0 duplicates
delivered, and 0 CRC/header/TX errors. Estimated on-air time over the rolling hour, across reboots:
≈ 1.84% (≈ 2.0% as charged). Details: `docs/bench-p16-reliability.md`.

## 10. Outdoor field testing (prepared 2026-11-11, not yet performed)

- Indoor bench success does not show that outdoor transmission is lawful. The equipment-approval
  and possession-authorisation questions in section 7 apply to outdoor use at least as much as indoors.
  Transmit outdoors only once the required permissions and equipment conditions are confirmed.
- The field firmware boots with the radio silent and transmits only after an explicit operator
  confirmation (`tools/outdoor_test/`). That is an operating safeguard, not a legal one.
- The 2.0% firmware airtime cap and the 0 dBm *conducted* ceiling remain enforced and are unchanged.
  They are engineering limits. Conducted power is not ERP: antenna gain and feedline loss are unknown
  until measured and recorded in the session metadata.
- PING+PONG alone is about 1.2% airtime per board (about 1.4% as the limiter charges it). The
  limiter window is cleared by a reset (D-030) while the regulation counts real airtime, so runs must
  not be repeated back to back and boards must not be reset to "make room".
- Movement tests are restricted to a private, controlled area at walking pace. No public roads, no
  driving, no connection to vehicle controls.

## Sources

- G.S.R. 853(E), 10 Dec 2021 (official text): https://www.thc.nic.in/Central%20Governmental%20Rules/use%20of%20low%20power%20Equipment%20in%20the%20frequency%20band%20865%20to%20868%20MHz%20for%20Short%20Range%20Devices%20Exemption%20from%20Licence%20Rules,2021.pdf
- G.S.R. 592(E), 8 Jul 2026, Radio Equipment Possession Authorisation Rules (official text): https://eservices.dot.gov.in/sites/default/files/circular-notifications/telecommunications-radio-equipment-possession-authorisation-rules-2026.pdf
- DoT Act & Policies index: https://eservices.dot.gov.in/act-and-rules
- Law-firm summary of the 2026 possession rules: https://www.legal500.com/intelligence/india/media-telecoms-it-entertainment/dot-notifies-rules-for-possession-of-radio-equipment
- Superseded (kept for history): DoT clarification ETA 865–867 MHz: https://dot.gov.in/sites/default/files/Clarification%20ETA%20865-867%20MHz.pdf
