# Polyglot finale status

Start status PREBUILD_ALLOWED. Work continues on the local finale-build branch. Hardware is NO-GO. The choice of real demo is UNDECIDED because no real AC recordings were available.

| Feature | Status | Evidence |
|---|---|---|
| Original hub, parser and approval | SIMULATED | Six baseline tests at be44fe2 |
| Original prediction experiment | LOCAL TEST | Baseline at 22900bf. The 12% noise case produced eleven wrong answers |
| Finale solver, framing and table generation | LOCAL TEST | Solver ae0e8d3, native matcher c37660e and benchmark 2ba4f03. Across 14 conditions the solver gave 928 correct predictions and 4,952 abstentions. All observed wrong-answer counts were zero. Sealed final check pending |
| Receive-only capture, press gate, USB fencing | LOCAL TEST | Native capture c37660e, line serialization b2090d6. The simulated Sony press now goes through the firmware decoder at bca5846 |
| Two persistent nodes, independent exact-call backup and fault injection | SIMULATED | Hub c4edc99, server fd60211, verified saves e3d1438 |
| Experiment history, locks, attempt ownership, rule approval and reconciliation | SIMULATED | Twelve server integration tests at fd60211. The lead reran them after merging |
| Persistent code/matcher tables and atomic rule updates | LOCAL TEST | e3d1438, 96 tests for storage and USB protocol |
| Correlated LoRa transactions and status screens | LOCAL TEST | d4965ee on the native virtual channel |
| Three-bulb WiZ adapter | LOCAL TEST | 5fc021b, 29 loopback cases including delayed replies, missing bulbs and cancellation |
| Two-node and one-node application images | COMPILED | Public configuration at the board integration checkpoint described in BUILD_LOG |
| Four-step stage page and repeated demo flows | SIMULATED | f756fdc browser verification at three viewports, 2ba4f03 ten clean HTTP runs for each demo |
| Restricted MCP and stage sentences | LOCAL TEST | 3347ef7 for MCP and offline sentences. At 3f8c298 the installed Claude client exposed exactly thirteen callable tools. The active model context and outbound schemas were verified with a loopback endpoint. Ten live provider sessions remain UNVERIFIED |
| Recording importer, frozen synthetic benchmarks and negative controls | LOCAL TEST | 2ba4f03, 14 benchmark conditions and 149 negative controls. Real recording NOT DONE. Final sealed check pending |
| Final clean-copy check and human bench | NOT BUILT | Final review and human measurements pending |

Each checkpoint records its subject or its preceding input commit. Resolve the exact checkpoint commit with git log. A document never needs to contain its own commit hash.

Sealed final synthetic captures were generated before any reviewer or builder started. SHA-256 is 29e9d023cfc75a1cd08e01a8f5fe9f2181133288a69c3f9bd78c1b07567dafcb. The lead retains the data outside the builders' checkouts until the final check.

Phase 0 completed. Contracts and vectors were introduced at 03e3479 and the CLI entry point in the following contracts update. The original DriveLink firmware and the five-library compatibility image are COMPILED. The original 152 DriveLink host tests and 89 Python tests are LOCAL TEST. Commands and sizes are in BUILD_LOG and the local workflow logs. Next are the three read-only Phase 1 reviews. No hardware tested.

Phase 1 started from da1cbf2 with three tool-free Opus reviewers and 3.9 GiB available RAM. Agent count is 3. Workflow session IDs:

- architect: f68fc8cf-ba0f-43b7-bb7d-aceb9cb4e169
- protocol: 998746d2-4cf5-4359-b192-5996cd5cebea
- prediction: 97e04f01-5e2a-4cd6-a22b-24e56b02b806

Phase 1 finished. All three Opus reviews returned structured inspection reports and requested changes. No builder started during review. Both protocol and prediction reviewers accepted the 13-byte FIRE and 15-byte RESULT with durable correlation and explicit terminal-state rules. The lead verified that upstream assigns seq at TX and queues ACKs before application dispatch. Revision 2 resolves pre-ACK validation, late replies, capture handoff, settled boundaries, two-fence lock ordering, lost-save states and corrupt-generation rollback. Detailed binding decisions and examples are in CONTRACTS.md and tests/vectors. Hardware timing and coverage require human tests. Agent count 3, failures 0. Next: isolated group 1 builders from the contract revision commit.

Group 1 began at 33a8785 in isolated worktrees. Three builders plus the lead meet the four-agent ceiling. The fourth builder (LoRa) follows the first wave. Total agents started: 6.

- solver branch finale-solver, session 855601a0-ea59-45ad-b892-865dbed77800
- hub branch finale-hub, session a60d635b-d43c-4ebf-b320-6a870e48d99c
- capture branch finale-capture, session a1d331ab-9747-4a19-b49b-7be02432d960

All three of the first builder sessions exited 1 at the Claude five-hour service limit. These are three interrupted runs with no accepted final report. Worktrees remain intact. The service reported a 22:40 IST reset; the lead scheduled resumption with each original session ID. Solver has a partial commit at 81e4538 and uncommitted follow-up changes. Lead checks on the stopped worktrees: 179 solver tests passed, 83 hub protocol tests passed and four failed, and the capture host harness had 39 setup errors from a strict C++ conversion diagnostic and two passes. None of these branches has been merged. Total distinct agents remains six.

Nikhil clarified that workflow agents mean Codex-deployed agents. The lead stopped the Claude CLI resume timer before it launched. The six earlier Claude sessions are recorded for provenance (three completed contract reviews and three interrupted builds). Three Codex builders took over the same solver, hub and capture worktrees. Workflow IDs are /root/solver, /root/hub and /root/capture. Total workflow participants started under the cap: nine, excluding the lead. The restricted Claude MCP client remains part of the product demo.

Group 1 progress. Codex solver ae0e8d3 and capture c37660e merged into finale-build. The lead reran all 225 solver and capture tests together (LOCAL TEST). The held-out final synthetic dataset has not been opened by the builders. The target toolchain compiled the updated receive adapter with two independent pulse counters (COMPILED, scratch build only). The three earlier CLI builder interruptions remain recorded as failures. Codex agent /root/link took the fourth group-1 assignment; total distinct agents so far is ten.

The two-node simulator and serial client from c4edc99 are merged. Lead rerun: 117 hub tests plus the cross-language pipeline test passed (118 total). A raw-USB-path simulation produced six distinct training events then an exact 48-bit, two-part comparison for the first 25°C press. Back-to-back presses without the required silence correctly abstained. Existing legacy call-flow and approval tests still fail against the old daemon (4 pass, 2 fail); the finale server and adjusted legacy expectations remain pending. Windows OS and hardware tests are unverified.

Group 1 completed the LoRa transaction and screens at d4965ee. Both native C++ lighting variants passed in the merged tree. All 152 original native cases passed in the link worktree. No change to radio_config.h. The lead added bounded capture output and the radio pump for board composition. The full finale setup/loop and bulb/storage services are still pending, so these results do not qualify either hardware route.

Group 2 started from fe97dc6. Three Codex builders own the HTTP/server lifecycle (/root/server), persistent node storage and USB operations (/root/storage), and the WiZ transaction (/root/bulbs). This brings the workflow count to 13. The lead verified a Group 1 compatibility compilation and exercised partial USB writes and fence ordering on the host. The Group 2 components and the full demo remain under development.

The server, WiZ and storage branches were merged at 278fd67, 04ca867 and 717c099 respectively. The lead reran all three groups of component tests. Codex workflow /root/mcp is the fourth builder of Group 2 and brings the cumulative agent count to 14. The first integrated two-node board application and the explicit one-node backup both compiled. No firmware was uploaded.

The board composition commit is df1f509. Read-only access to archived attempts is at da15b6c. At f697848 the call-button and the predicted-temperature demos both passed across the real C++ USB, capture, matching, storage and virtual radio stack with three loopback WiZ peers. These are LOCAL TEST results. At this checkpoint the integrated Linux test run had 484 passes and one deliberately deselected test for the pending MCP parser. It is not the final check.

Group 2 complete. MCP and the offline parser are LOCAL TEST at 3347ef7. Twenty stdio, typed-route, parser and launcher tests passed after the last merge. With the actual merged daemon running on loopback, the lead also ran the launcher health check. The thirteen-tool server responded and the installed Claude CLI registry reported four enabled plugins. No live model session started. Live Claude inventory and the ten live stage-sentence sessions remain UNVERIFIED.

The next Group 3 builders are /root/web and /root/recordings for the page, evaluation and repeatable stage checks. The existing feature table will be reconciled with their evidence at the next checkpoint.

Group 3 finished. /root/web produced the keyboard-operated projector and mobile UI at f756fdc; /root/recordings produced recording import, the synthetic evaluation and two ten-run rehearsals at 2ba4f03. Agent count 16 including the six initial Claude workflows. The lead reran the merged browser/history tests (2 passed) and recording/stage tests (25 passed). No observed wrong synthetic predictions. The comparison by noise and encoder is in PREDICTION_RESULTS.md. The live simulator is available on the laptop at port 8770.

Phase 3 integration. The local check started at f4e03cb and passed 532 Python/host integration cases, all 152 DriveLink native cases, both synthetic benchmarks, both public board builds, a configured compile-only board build and repository hygiene. This was an integration run during development. Workflow /root/join brings the total agent count to 17. It reproduced a radio receive clock-order error and a USB capture snapshot that mixed observations from different times. The fixes are b1751cf and dbdfbc4. Its 54 affected tests passed. The lead separately reran four radio/room cases and six storage/USB cases after the merges. Sony-only source recordings now leave the AC demo choice UNDECIDED at ab1889f. All 23 recording tests passed.

At 82267ad, the receive-age and ACK timing corrections from e50b4eb were merged. The agent's 83 affected checks passed. The lead reran both cold-boot demos and both light variants, then built both ESP32-S3 images. Both used 80,168 bytes of static RAM. Two-node used 460,889 bytes of flash and one-node used 451,893 bytes. Board timing remains a bench measurement. The lead also exercised every eligible judge choice across ten clean simulated runs, each with a different untaught temperature for the final light action. All ten passed, as did ten independent call-button runs with prediction disabled. The second integration agent, /root/join_client, is checking restrictions in the real CLI with a loopback service that performs no inference. Cumulative workflow count 18, including the three original interrupted runs.

Phase 3 complete at 717a9bc. Both joined firmware images compile, both cold-boot demos pass and the lead reran all 22 launcher/MCP checks after merging 3f8c298. The runner now verifies the installed CLI's active context and outbound tool schemas using a local endpoint that performs no inference. The ten live provider sessions remain UNVERIFIED. The independent Phase 4 reviews use the immutable 717a9bc tree. The first group is /root/review_prediction, /root/review_interop and /root/review_nodes. Cumulative workflow count 21, including the three earlier interrupted runs.

Both Phase 4 review groups delivered written reports on 717a9bc. The second group was /root/review_persistence, /root/review_boundaries and /root/review_stage (24 cumulative workflows). The lead closed the boundaries worker after receiving its written findings, test results and clean-checkout evidence. Its separate chat completion was interrupted. Findings from all six reports are in REVIEW_RESULTS.md. The lead independently observed the early ambiguous result, stale displayed solution and simulator accepting a busy receiver at experiment start. Separate disproof reviews began with /root/verify_usb, /root/verify_reset and /root/verify_disabled (27 cumulative workflows). No fixes from these reviews are verified yet.

Phase 4 complete. Ten separate Codex workflows independently examined the highest-priority findings against 717a9bc. /root/verify_usb, /root/verify_reset, /root/verify_disabled, /root/verify_capacity, /root/verify_backup, /root/verify_header, /root/verify_matchers, /root/verify_first_press and /root/verify_new_draft confirmed their respective behavioral issues. /root/verify_client_scope confirmed the timing of the live runtime message and found no evidence of extra model privileges; the pre-prompt same-client check covers the connected server and effective tool context. All ten written disproof reviews were received. The other findings received lead review. Cumulative workflow count 34. The acceptance clarifications for the ensuing fixes and their shared state examples are at 6565a84. Hardware remains NO-GO.

Phase 5 first fix group merged at `eba2dee`. Three Codex workflows brought the cumulative count to 37. `/root/fix_experiment` fixed the first teaching release, early ambiguous results, stale provisional predictions and human Stop during an unanswered check (`abda6fa`). The lead ran 24 server, history, API and rehearsal tests on the merge. `/root/fix_hostrules` corrected public state during reset, proposals during unresolved resets, unhealthy readbacks, crash-recovered trigger inventory and reconnect before orphan cleanup (through `e852d5b`). All five failures reproduced before repair. The lead reran 12 reconciliation, API and history tests after the last merge. `/root/fix_nodes` fixed the receive-header timer, stable Wi-Fi readiness across timer wrap, and saved-rule execution under sustained USB backpressure (through `c2cfa78`). All 85 selected native checks passed in its worktree. On the merge the lead reran seven native room and capture-output cases, including exact and temperature cold boots with no USB credit.

The public synthetic evaluation at `c2bd285` reproduced all 14 conditions and 868 encoder rows. Its corrected repeated-capture negative control now abstains for reuse of the same capture. The lead recorded the replacement manifest, original manifest and input digest in PREDICTION_RESULTS.md. The pinned Claude client's thirteen-tool inventory check uses no provider inference. The ten requested live sessions remain UNVERIFIED.

The second fix group started from `eba2dee` with 9.3 GiB available memory and 26 GiB free disk. The workflows are `/root/fix_interop` (native/simulated matcher and capture parity), `/root/fix_capacity` (verified removals at full journal capacity) and `/root/fix_stage` (human approval and retry projection). Cumulative count is 40. The sealed signals remain outside their checkouts. Final reviews, clean-copy verification and the physical bench are pending.
