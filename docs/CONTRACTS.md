# Polyglot finale contracts, revision 1

This document defines the interfaces on the finale branch. Builders send format changes to the lead. Values and examples in tests/vectors use the same revision. All ranges below include both endpoints. Reject unknown versions, extra fields, duplicate JSON keys, booleans in integer fields, floats, truncated input and noncanonical encodings at trust boundaries.

## USB and storage

115200 baud, UTF-8 JSON objects, one per LF. Accept CRLF. A request is at most 512 bytes excluding the terminator. A response or event is at most 16,384 bytes. Discard an overlong line through its LF. In the finale build the serial input has no chat fallback. Reject debug text on the command side. Node debug logs never start with a JSON object. A recoverable req is a positive signed 31-bit integer. Exactly one final reply per request uses ev=reply, req and ok. On errors include error from the list below. Malformed lines without a recoverable request ID produce an error event. No unsolicited message completes a pending request. A reconnect abandons all outstanding requests. Never reuse an ID during a connection. Time out ordinary requests after 3 s and verified writes after 5 s. A timeout on a write has an unknown outcome until reconciliation.

| op | Request fields in addition to op and req | Fields in success reply |
|---|---|---|
| hello | none | version=1, node="A", boot, simulated, build ("two-node" or "one-node") |
| list | none | codes (array of {slot,code}), matchers (array of {slot,sha256}), rules (array of six-byte arrays), boot, seq, experiment (id or null) |
| experiment_start | experiment (32 lowercase hex) | boot, seq (capture counter at start) |
| experiment_stop | experiment | boot, seq (final capture fence) |
| code_put | slot 1–32, code | slot, code |
| matcher_begin | slot 33–36, length 1–2048, sha256 (64 lowercase hex digits) | upload (32 lowercase hex) |
| matcher_frame | upload, offset, data (lowercase hex, 1–176 decoded bytes) | next (cumulative offset) |
| matcher_commit | upload | slot, sha256 |
| rule_put | rule (array of six byte values) | rule |
| rule_del | id | id |
| rules_clear | none | rules=[] |
| action_run | action (240 or 241) | request_id (16 lowercase hex digits, also present in subsequent fire events) |

code is {proto,bits,value}. proto is an uppercase known fixed decoded IR protocol identifier of up to 24 ASCII letters, digits or underscores. Reject UNKNOWN, hash fallback, overflow, zero bits and extended state. bits is 1–64, value is "0x" followed by exactly ceil(bits/4) uppercase hex digits, with unused high bits clear. Store and compare all fields. Only A accepts USB operations. One staged upload at a time, exact consecutive offsets, 5 s inactivity limit. Revalidate slot references on commit. On gaps, conflicts, checksum or storage failure discard staged data. Preserve old data under interruption. Success requires complete persisted readback. Repeated identical writes may return success after verification. Refuse changes to a referenced slot. Rule IDs are 1–32. Each six-byte rule is [1,id,trigger,dest,action,1]. dest=2 for two-node firmware or 1 in the one-node build. Reject unspecified flags and missing triggers. No AI operation can choose a wire destination. Reset clears only rules and pending drafts. Serialise mutations, reset and slot allocation.

Store records in two checked generations. Encode version, generation, declared length and checksum, check the full payload and all references, then publish the verified generation atomically. On boot recover the newest valid committed generation. With ambiguous or inconsistent state disable execution and expose an error. No replay of a pending action on reboot. Report drift on reconnect.

Errors are bad_json, line_too_long, bad_request, unknown_op, bad_version, bad_slot, bad_code, bad_rule, missing_trigger, in_use, busy, full, bad_offset, bad_length, bad_checksum, bad_matcher, store_error, unavailable, capture_loss, timeout, disconnected, unknown_result. Error events use ev=error and error. Decoded events have ev=rx, node="A", code and repeat (boolean). Rule events have ev=fire, rule (0 for manual), action, request_id and stage (heard, sent, delivered, confirmed, failed or unknown). Errors add error. Only confirmed indicates that every listed bulb freshly reported its expected state. Every simulated API response, screen and activity view identifies its source as SIMULATED.

## Experiment ordering

A generates a fresh 128-bit boot identifier in lowercase hex per boot. Use a monotonic capture counter seq (0 initially, valid through 2^32-1, fail closed at exhaustion). Every received physical frame during experiment mode consumes exactly one seq, including unknowns and repeats. Emit {ev:"raw",experiment,boot,seq,timings,overflow}. timings is an alternating mark/space array of 1–1023 positive integer microseconds, uint32 each. Omit leading idle time. Capture truncation, queue overrun or inability to report a capture invalidates the experiment. A bounded per-loop writer emits complete lines without blocking radio processing. Do not discard an uncertain frame as noise. For v1 there is no exemption for noise in lock eligibility.

A starts counting for an experiment before replying to start. Its list reply is a fence: queue it strictly after all raw events through its snapshot and before events from later captures. End likewise drains all captured signals before the stop reply. A session cannot perform normal automation in experiment mode. Stop explicitly before the disconnected demo.

Use one ordered server-side event consumer. Persist raw data and sequence validation before publishing any event. Pending labels refer to requested temperatures only, confirmed by a person on the page, with the exact capture sequence. Two independent presses must agree, separated by at least 700 ms silence, measured on A (attach end-of-capture monotonic ms as end_ms to raw and rx). Hold repeats update the last-heard time. Changing settings requires all intermediate presses to be covered. Check against the entire stream, including unlabelled events.

Use a node fence and an ordered transaction for lock and human check arming. Lock stores the checked prefix boot and seq, experiment, temperature, profile and model hashes, parts and bits, UTC time and random nonce. A lock is only published after durable commit. Record and compare any captures that arrive between the fence and publication; invalidate if absence up to publication cannot be established. Check arming uses an ordered fence, counts the first following frame and appends an immutable attempt; if a capture could have raced arming and cannot be assigned unambiguously record BAD CAPTURE. Close armed checks as interrupted if the stream is lost. Restart, reconnect, missing or wrong seq/boot invalidates unfinished experiments. No final-check or predicted frames may train any model. Results MATCH / MISMATCH / BAD CAPTURE / INVALID: ALREADY HEARD. Compare the actual bits and part boundaries with all pre-lock captures too. Never replace attempts. SHA-256 is an integrity digest only.

## Timing profiles and matcher payload

Wire encodings below use big-endian integers. A v1 pulse-distance profile has four inclusive timing windows (lo,hi), in this order: data mark, zero space, one space, inter-part gap. Each bound is uint32 in microseconds. Zero and one windows must have a rejection band and the one window must end before the inter-part gap starts. Frames can contain 1–8 parts and at most 512 data bits total. Each part descriptor contains a uint16 bit count (positive), one byte flags (bit 0 has header, bit 1 has stop mark), and two uint32 window pairs for header mark and space. With no header all four header bounds are zero. Otherwise bounds are positive and ordered. Compare in acquisition order. Each part comprises optional header pair, bit-count data mark/space pairs, and an optional final data-window stop mark. For a subsequent part require a stop mark and a gap space before its header or data. At the end accept only the declared shape, including the final stop mark if declared. A recorder that includes trailing idle needs an explicit, documented normalisation outside frame(). Timing uncertainty, overflow, a wrong part length or any surplus timing returns unsupported. Use integers only to learn profiles and frame signals. Match the complete frame with the taught settings. Profile learning and signal-quality rejection belong to the solver, never A.

Matcher payload = ASCII PGM, version byte 1, part count byte, four global window pairs, descriptors, row count byte (1–16), then rows in strictly ascending temperature order. Each row is a signed big-endian int16 temperature and ceil(total bits/8) packed bytes, acquisition bit first at bit 7. Concatenate parts for packing only after verifying every boundary. Padding low bits must be zero. No duplicate complete frames. Missing temperatures in the approved range prohibit the rule. Remote settings may be indistinguishable; human checks of power-off, fan and mode are required. Exact and matcher overlap uses lowest enabled matching rule ID once after a 700 ms silence gate. A held frame extends that gate even when ignored.

For HTTP status and persistence, a decoded frame is an array of nonempty "0"/"1" strings, one per part. A model returns either {status:"PREDICTED",parts:[...]} or {status:"ABSTAIN",reason,next_temperature}. next_temperature is an untaught whole number or null. At least three distinct taught temperatures with two confirmed captures each are required. Every supported hypothesis is considered. Search exhaustion is an abstention.

## LoRa and bulbs

DriveLink v0.2 gives a RESULT its own sender sequence and uptime. Neither identifies the FIRE being answered. A link ACK separately identifies a sender and seq, which can wrap across boots. The following v1 extension is proposed for reviewer agreement. Type=0x10. FIRE payload [03,dest,action,rule,01,request_id:u64]. RESULT [04,dest,rule,status,01,request_id:u64,fire_seq:u16]. All constants before u64 are one byte. Receiver verifies exact length, version, enrolled sender ID and destination. Request IDs are nonrepeating, durable monotonic values from A. Reserve a range before first use and fail closed on ambiguous storage, wrap or loss of allocator identity. B persists a high-water mark before allowing a bulb action; reject previous requests after reboot. A requires the pending peer, ID, rule and actual transmitted FIRE sequence before accepting its result. No queued work survives a reboot. A duplicate can be re-ACKed and report its original outcome without acting again. Only one FIRE at a time. Radio frames are unauthenticated. This system controls harmless lights only.

FIRE requires an ACK in ALERT class. RESULT is ALERT without ACK. Do not start bulb work before successful on-air ACK completion for the specific FIRE. Drop an expired ACK reservation. Reject busy, disconnected or unready B immediately; it never resumes deferred work when Wi-Fi returns. B's bulb budget is 2000 ms. A waits at most 7000 ms from submission (2000 ms FIRE TTL + frame and ACK + bulb budget + 2000 ms RESULT TTL + frame margin). Expiry means unknown result. Existing MAC airtime, retry, TTL and radio settings remain binding. Use status=1 only for fresh confirmation from all configured bulbs; 128=bad request, 129=unconfirmed, 130=busy, 131=unavailable, 132=storage error. Other values fail closed. Validate result against the actual pending transaction, including cases where the ACK was lost.

Allowlist MACs; an empty list disables actions. Discover using getPilot and send setPilot unicast only. Isolate discovery from post-action readback, bind reply source address and port, method, expected MAC, request ID where echoed and exact boolean state. When IDs are unavailable use a fresh local UDP return port per verification transaction and discard older sockets' replies. Never infer state from a setPilot reply. Simulators bind only 127.0.0.1. Only an explicit build can enable the one-node backup. Both network modes require human tests.

## Local API and approval

Listen only on 127.0.0.1. Validate Host including port and exact Origin for HTTP and WebSocket. Reject null or foreign Origin, form and simple content types on mutations. Page-only endpoints require exact same origin and an unguessable page-only header token. Local MCP calls without a browser Origin use a dedicated local header and only the thirteen allowlisted tool routes. No endpoint accepts arbitrary command forwarding, raw data from AI, a filesystem path or caller-controlled URL. Simulated presses select a documented typed remote control only. CSP, no-store and clickjacking protection apply to the page. No token in public state, WebSocket, logs or error text. A local process with unrestricted HTTP or files can obtain the page token. Restricting Claude's tools is a demo safeguard.

Drafts bind canonical action, trigger content digest, range, settings, matcher bytes and read-back. Changes require a new immutable draft. A digest mismatch on approval or execution rejects the draft. Only a human page action approves, rejects, labels a requested capture or arms a check. Store pending → saving → active only after verified trigger and rule readback. On a lost reply query list and compare exact bytes/digests, else report failed with unknown outcome. No automatic replay. A read-back for below 24 with extrema 18–28 includes “18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered.”

## Integration points

Python imports polyglot.predict.make_profile(captures), frame(raw,profile), solve(training,target), build_matcher(training,lo,hi). raw is an event object as above (timings and overflow mandatory). training maps an integer temperature to a pair of separate raw events. The solver must accept no held-out examples. make_profile takes a flat list of training captures and returns a JSON object {"version":1,"mark":[lo,hi],"zero":[lo,hi],"one":[lo,hi],"gap":[lo,hi],"parts":[{"bits":n,"header":null or [[lo,hi],[lo,hi]],"stop":true or false}]} or raises ValueError. frame returns the parts string array or raises ValueError. solve success adds profile and model_hash as lowercase SHA-256. build_matcher returns bytes in the PGM format, raising ValueError on any uncovered temperature.

Hub.start(), stop(), request(op,**fields) are coroutines. Hub.on_event is one awaitable callback consuming unsolicited events in wire order. Requests resolve to validated full success replies, or raise HubError with a fixed .code. SimHub implements the same API; press(button) and press_temperature(temp,**supported_faults) are explicit simulator-only entry points. SerialHub uses a pyserial reader thread with a bounded event handoff on Linux and Windows. Make request and event dispatch independent of slow HTTP clients. Neither ordered event consumption nor a node fence may deadlock on a nested request.

Public GET /api/state and WebSocket /ws expose one redacted snapshot schema. Top-level keys are simulated, connected, build, signals, experiment, drafts, rules, activity and drift. experiment is null or includes id,status,taught,heard,request,solution,lock,attempts. Mutations accept JSON objects, return JSON with ok and relevant fields or error; status codes 400 invalid, 403 unauthorised, 409 state conflict and 503 unavailable. Redact all private headers and unknown input from errors. Tool mapping:

| name | route | input |
|---|---|---|
| list_signals | GET /api/signals | none |
| learn_signal | POST /api/learn | name (exact trigger only) |
| experiment_start | POST /api/experiment/start | none |
| experiment_request_capture | POST /api/experiment/capture | temperature |
| experiment_status | GET /api/experiment | none |
| experiment_solve | POST /api/experiment/solve | temperature |
| prediction_lock | POST /api/prediction/lock | temperature |
| prediction_status | GET /api/prediction | none |
| propose_rule | POST /api/rules/propose | action and exactly one of trigger (name) or range (object with min,max or below; integers in °C) |
| rule_status | GET /api/rules | optional id (string query) |
| delete_rule | POST /api/rules/delete | id |
| recent_activity | GET /api/activity | none |
| send_signal | POST /api/send | name (amma_light_on or amma_light_off) |

MCP header X-Polyglot-Client: mcp. Page header X-Polyglot-Human with secret served in index HTML only. Page-only POST routes: /api/experiment/confirm {seq,temperature}, /api/experiment/stop {}, /api/prediction/check {}, /api/drafts/{id}/approve {}, /api/drafts/{id}/reject {}, /api/reset {}, /api/parse {text}, /api/sim/press {temperature} or {button}. Do not add these to MCP. Human labels are separate from requesting a capture. Demo uses same-origin page buttons and the thirteen restricted MCP tools.

## Ownership

Lead owns this contract, vectors, build configuration, firmware main.cpp, README, docs and scripts/check.sh. Solver owns polyglot/predict except recordings.py and evaluate.py. Hub owns hub.py, protocol.py, rules.py and simulator modules. Firmware capture owns capture*, frame* and matcher*. Link owns DriveLink protocol/link/transport changes, node messages and displays. Server owns daemon, persistence, experiment and API modules. Storage owns firmware store*, rules* and serial_api*. Bulbs owns wiz*, Wi-Fi adapters and fake bulbs. MCP owns mcp_server.py, nlrule.py, safety.py and scripts/claude-demo.sh. Web owns web/ and page tests. Recordings owns recordings.py, evaluate.py and recording and end-to-end test scripts. Each builder owns its corresponding tests outside shared vectors. Lead coordinates changes spanning owners.

The simulator launcher uses python -m polyglot.daemon --host 127.0.0.1 --port 8770 --data DIR. Omitting --serial always selects simulation. DIR/simulated node storage and server state use separate files. The server rejects any non-loopback host argument. The two finale PlatformIO environments are polyglot and polyglot_one_node. The drivelink environment is the reference build.
