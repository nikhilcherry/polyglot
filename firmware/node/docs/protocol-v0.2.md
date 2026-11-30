# DriveLink protocol v0.2: wire format, MAC and reliable delivery

Status: **DRAFT, running on two boards.** Implemented in `src/protocol/` (wire format) and
`src/link/` (MAC, ARQ, priority queue), unit-tested on the host and exercised over the air
(bench report: `docs/bench-p16-reliability.md`). Byte order is big-endian throughout.

v0.2 replaces v0.1 (`version` byte 0x01). v0.1 frames are rejected as `UNSUPPORTED_VERSION`.
Changes: the ACK type (0x04), the `ACK_REQUESTED` flag, and the link behaviour below.
The packet layout and the 64-byte limit are unchanged.

## Packet

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 2 | magic | `0x44 0x4C` ("DL") |
| 2 | 1 | version | `0x02` |
| 3 | 1 | type | see "Message types" below |
| 4 | 1 | flags | bit 0 `ACK_REQUESTED`; bits 1–7 reserved (must be 0). Allowed flags depend on the type, see below |
| 5 | 4 | sender_id | node ID (provisional: low 4 bytes of the base MAC, D-005) |
| 9 | 2 | seq | per-sender, +1 per **message** (a retransmission repeats it), wraps 65535 → 0. Starts at a random value each boot. |
| 11 | 4 | timestamp | sender **uptime** in ms at the first transmission (a retransmission repeats it). Not wall-clock time. |
| 15 | 1 | payload_len | 0..46 |
| 16 | n | payload | type-specific |
| 16+n | 2 | crc16 | CRC-16/CCITT-FALSE over bytes 0..15+n |

The fixed overhead is 18 bytes, and the maximum packet is 64 bytes. Airtime at SF7/125 kHz/CR 4/5,
calculated and matching RadioLib on both boards:
- PING (18 B): 51.456 ms
- ACK (26 B): 61.696 ms
- PONG (30 B): 71.936 ms
- 64 B: 118.016 ms

**The 64-byte limit is kept.** Nothing in v0.2 needs more: the ACK is 26 bytes, and the
largest TEXT still fits. A larger limit would lengthen the worst-case frame (and so the
worst-case priority inversion and the retry airtime) for no current benefit.

**The CRC detects accidental corruption only. It is not authentication.** Anyone can
forge a valid packet, including an ACK. Phase 3 adds authentication.

## Receiver validation order

A packet is rejected at the first check it fails. Each check reads only bytes that the
earlier checks have proven to exist.

1. length ≥ 18 (`TOO_SHORT`) and ≤ 64 (`TOO_LONG`)
2. magic (`BAD_MAGIC`)
3. version == 2 (`UNSUPPORTED_VERSION`)
4. payload_len ≤ 46 (`PAYLOAD_TOO_LONG`) and 18 + payload_len == length (`LENGTH_MISMATCH`)
5. CRC (`BAD_CRC`)
6. type implemented (`UNKNOWN_TYPE`); flags ⊆ the flags allowed for that type (`RESERVED_FLAGS`)
7. sender_id ≠ own ID (`OWN_PACKET`)
8. duplicate filter: `NEW`, `LATE` and `SENDER_RESTARTED` are accepted. `DUPLICATE` and
   `TOO_OLD` are not delivered; a `DUPLICATE` that carries `ACK_REQUESTED` is ACKed again
   (the sender is retrying because our ACK was lost).

## Message types

| Code | Name | Allowed flags | Payload | Status |
|---|---|---|---|---|
| 0x01–0x03 | HELLO, HELLO_ACK, HEARTBEAT | — | — | reserved (Phase 2) |
| **0x04** | **ACK** | none (an ACK is never acknowledged) | 8 bytes, below | **implemented** |
| 0x05–0x0F | link | — | — | reserved |
| 0x10–0x2F | TELEMETRY, INTENT, ALERT | — | — | reserved (Phase 4) |
| 0x70 | PING | none | empty | implemented |
| 0x71 | PONG | none | 12 bytes, below | implemented |
| 0x72 | TEXT | `ACK_REQUESTED` | 1–46 bytes UTF-8, not NUL-terminated | implemented; diagnostic/test |

PONG payload: `ping_sender_id`(4), `ping_seq`(2), `ping_timestamp`(4, echoed unchanged),
`ping_rssi_dbm`(int8), `ping_snr_qdb`(int8, 0.25 dB steps). The pinger computes RTT as
`now − ping_timestamp` on its own clock.

ACK payload: `acked_sender_id`(4) and `acked_seq`(2) identify the acknowledged message (the
original sender and its sequence number); `rx_rssi_dbm`(int8) and `rx_snr_qdb`(int8) report
how the ACK sender heard it. The two quality bytes are free: 24 and 26 bytes are both 8 coded
blocks at SF7/CR 4/5 (checked by a `static_assert`). The ACK's own header carries the
acknowledging node as `sender_id`.

## Duplicate detection

Each sender has a 32-packet sliding window on `seq`, with wrap-around comparison. State
is forgotten after 60 s of silence (8 senders tracked, least recently seen evicted).
A `seq` far behind the window is accepted as a sender restart only if the sender's
uptime is ≤ the local time elapsed since its newest packet arrived (+1 s slack).

Because a retransmission repeats `seq` and `timestamp` byte for byte, a copy that arrives
after the original is a `DUPLICATE`: it is re-ACKed but **never delivered to the
application twice**. A copy that arrives after more than 32 newer frames from the same sender
is `TOO_OLD`: it is neither delivered nor ACKed, so the sender eventually reports failure.
That errs towards "not delivered", never towards a duplicate. This is unauthenticated, so it
is **not** replay protection.

## Medium access (MAC), `src/link/mac.*`

One frame at a time, never blocking: `IDLE → BACKOFF → CHANNEL_CHECK → TRANSMITTING → IDLE`
(or `AWAITING_ACK` for frames that request one).

- **Initial random backoff** of 0..CW−1 slots before *every* attempt (CW = 8 slots of 12 ms;
  ACKs: 0..1 slot). Two nodes that become ready at the same moment, for example both
  answering the same event, rarely start their channel checks in the same slot.
- **Channel check.** If a reception is already in progress (a frame waiting to be read, or a
  latched `HEADER_VALID` / `PREAMBLE_DETECTED`), the channel is busy without running CAD,
  because CAD would abort that reception. Otherwise the radio runs a 4-symbol LoRa CAD
  (4.6 ms measured). If CAD detects a frame, it hands over straight to RX (`CAD_GOTO_RX`).
- **Busy → binary exponential backoff:** CW doubles (8 → 16 → 32 → 64 slots) and the next
  check comes 1..CW slots later.
- **Free does not mean collision-free.** A node's preamble reaches the air ~6.3 ms after its
  CAD said "free" (measured: 0.9 ms staging + 5.4 ms SetTx/PA ramp), and another CAD needs ~2
  symbols of it. Two checks that start less than ~8.4 ms apart can therefore both see a free
  channel. The 12 ms slot keeps different slots apart. The same slot still collides
  (probability ~1/CW for two simultaneous starters), and those losses are recovered by ARQ,
  not assumed away.
- **Duty cycle** is checked before every channel check and charged at TX start for every
  attempt, retries and ACKs included. A refused frame is re-tried every 1 s until it expires.

## Priority classes and stale data, `src/link/tx_queue.*`

Strict priority, best first. A bounded queue holds 8 frames.

| Class | Traffic today | TTL (stale after) | Retries if ACK requested |
|---|---|---|---|
| CONTROL | ACK | 300 ms | — (never ACKed) |
| 1 ALERT | reserved type (Phase 4) | 2 s | 3 |
| 2 INTENT | reserved type (Phase 4) | 1 s | 2 |
| 3 TELEMETRY | reserved type (Phase 4) | 2 s; a newer sample supersedes an older one | 0 |
| 4 HEARTBEAT | PING, PONG | 1.5 s | 0 |
| 5 TEXT / DEBUG | TEXT | 10 s | 3 |

- **FIFO within a class.** A retry keeps its original enqueue time, so it stays ahead of newer
  messages of its class.
- **Stale handling.** A frame older than its class TTL is dropped (counted per class), never
  sent late. A newer PONG to the same pinger supersedes an unsent older one.
- **No head-of-line blocking by lower classes:**
  - A frame does not start if a better-class frame becomes ready before it would finish. This is
    re-checked at the end of backoff, so an ACK that becomes due 10 ms after a reception is
    never stuck behind our own TEXT.
  - A better-class frame preempts a lower one that is still in backoff.
  - A full queue evicts the newest frame of the worst class, but only for a strictly better
    class; otherwise the new frame is refused.
  - **Bound:** a high-priority frame waits for at most one lower-priority frame already on air
    (≤ 118 ms + 7 ms) plus, if we are waiting for an ACK, the rest of the ACK window (≤ 160 ms).
- Low-priority traffic can be starved by sustained high-priority traffic; its TTL then
  expires it, which is reported, rather than letting it be sent stale.

## Reliable delivery (ARQ), stop-and-wait

- The sender sets `ACK_REQUESTED` (today: TEXT). After the frame is on air, it waits
  `ACK_TIMEOUT` = 160 ms and sends nothing but ACKs it owes others, so it never talks over
  the ACK it expects. The timeout covers the turnaround (10 ms), the ACK's backoff (≤ 1 slot),
  one CAD, the ACK on air (61.7 ms + overhead) and 30 ms of slack (`static_assert`).
- **No ACK → retry** after a random backoff uniform in [20 ms, 200 ms × 2^(k−1)] for retry k. At
  most **3 retries (4 attempts)**, and never after the class TTL. The outcome is reported once:
  `DELIVERED` (with tries and ACK round-trip) or `DROPPED` (`RETRIES_EXHAUSTED`, `EXPIRED`, …).
- **Receiver:** queues the ACK 10 ms after the frame (turnaround), as CONTROL, for every copy
  it hears. It delivers the message once.
- **A late ACK** that arrives while the retry is in backoff or on air still completes the
  message, and the retry is abandoned or ignored.
- Ordering is not guaranteed: a retry may be delivered after a newer message.
- **Two-node scope.** There is no destination field, so any node that hears an `ACK_REQUESTED`
  frame acknowledges it. With more than two nodes, ACKs would collide and the first one would
  confirm delivery to everybody. Multi-node unicast needs addressing (Phase 2 design item).

## Link behaviour (PING/PONG)

- **Ping schedule:** every 10 s ± 1 s random jitter, queued as HEARTBEAT. The first ping comes
  1–10 s after boot.
- **Ping cycle:** opens when the PING is actually transmitted (its timestamp = transmission
  start). The peers *expected* to answer are those connected at that moment. The cycle closes
  when all have answered, or after 2 s.
- **Answering:** an accepted PING queues a PONG after a random 20–200 ms delay. A PONG counts only
  if it names our node ID, our open ping's seq **and** its timestamp.
- **RTT:** `now − echoed timestamp`, on the pinger's clock. It includes the reply delay, the PONG's
  MAC backoff and both airtimes.
- **Peer state:** connected while heard within 31 s, lost after that, forgotten after 5 min. Loss
  resets APC to the power ceiling.
- PING and PONG are not acknowledged: a lost one costs one ping cycle (PDR sample), by design.
