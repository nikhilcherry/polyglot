# Integrating the Node A receiver

## Setup

Keep one static `GpioEdgeSource`, `CaptureEngine engine(source)`, `PressGate gate` and `RawEventEncoder writer`. In setup, call `source.begin()`, then `engine.begin(captureNowUs(), sourceStarted)` with that return value. Call `gate.begin(captureNowUs() / 1000)`. GPIO4 is the receive input. Reserve PCNT units 0 and 1 for this source and attach its interrupt on the main-loop core. Another GPIO interrupt handler or IRrecv on that pin would replace the capture handler.

For hello, use `CAPTURE_IDLE_US` (50000), `engine.seq()` and `engine.capable()`. A failed PCNT setup disables experiments. Both physical counters and their GPIO routing still require bench verification. The counters have coprime limits. The engine invalidates an experiment when it cannot verify both counters within four seconds. Call `engine.noteUnavailable()` for any known interval that may delay ISR timestamps or prevent capture or delivery. Edge counts alone cannot verify timestamp accuracy.

## Loop and rule dispatch

1. Service the radio and its deadlines on every loop. Call `engine.poll(captureNowUs())` once per turn. It consumes at most 64 queued edges. Keep the capture engine, encoder and pattern tables off the task stack.
2. On a change to `engine.lossEvents()`, call `gate.block(nowMs)` and schedule the independent `encodeCaptureLossEvent` line. Keep the notification pending until it is written. Loss may occur with no representable raw frame.
3. At the head of the four-entry capture FIFO, call `analyse(*engine.front(), table)` and `gate.observe(observation)` exactly once, including for unknown signals, repeats and experiment frames. Populate `TriggerTable` with the verified store generation, decoded-code pointers at indexes 0–31 and parsed-matcher pointers at indexes 0–3. Clear empty slots and rebuild the views on every store generation change. Use `parseMatcher(data, length, matcher)` on committed readback before publishing any matcher. Decoding and matching are bounded at 1023 timings per capture and four matcher slots.
4. For an experiment frame, start `writer.begin(capture, bootId, engine.experimentId())`. When `observe` returns `hasCode`, format an RX line with `encodeRxEvent(capture, report.code, report.repeat, ...)`. Send raw first and optional RX second. A single serial writer owns these and all other lines, including replies. On each turn take only a small chunk (for example 64 bytes) within available TX capacity. Retain any unwritten suffix after a short write and send it before generating another chunk. Only call `engine.popFront()` after all lines for this capture have been consumed by the writer. Keep polling the receiver throughout. A disconnect or an irrecoverable output failure invalidates the experiment.
5. Call `gate.poll(nowMs, engine.receiverIdle() && !engine.queued(), table.generation, rules, count)`. Use `RuleRef` for the verified enabled rule IDs and their trigger slots. A nonzero result is the lowest matching rule ID once after at least 700 ms of silence. Dispatch only with healthy storage, no active experiment and a ready action path. Drop a rejected dispatch immediately. Call `gate.block(nowMs)` at both experiment boundaries, on reset, and on capture loss. Keep ordinary action admission and exact learning under the appropriate USB and storage policies.

Use `captureNowUs() / 1000` for all gate timestamps. An idle fence may still have completed raw events queued for output.

## Command fences

- For start, first exclude an active write, upload or action. Call `engine.startExperiment(id, captureNowUs(), fence)`. An OK result has already enabled counting. Put its reply ahead of every raw event with seq greater than the returned fence.
- For list, call `engine.fence(captureNowUs())` once and freeze the fence with its reply. Finish every capture through that sequence before emitting the reply. Hold every later raw event behind the reply. Use `engine.pendingThrough(fence.seq)` and any remaining TX suffix to implement the boundary.
- For stop, call `engine.stopExperiment(id, captureNowUs(), fence)` and retry Pending on later loop turns while continuing to service radio and capture. Apply the same FIFO barrier on OK. If the receiver cannot settle within the deadline, call `engine.abortExperiment` to invalidate it and return the failed outcome. On disconnect close or invalidate the owning experiment. Leave its sticky error observable until the next valid start.
- Serialize boot ID and the stored fence's `seq`, `nowMs`, `receiverIdle` and `captureLoss` into the contract fields. Recheck for loss before publishing a held fence reply and propagate any intervening failure conservatively. Serialize session and request IDs through the USB command layer.

Host coverage includes the edge FIFO, both independent count residues, counter and queue loss, sequence fences, decoding, native multipart matching, press gating and chunked event generation. The actual GPIO, PCNT, serial timing and radio coexistence require the human bench procedure.
