# Polyglot finale status

Start status PREBUILD_ALLOWED. Pre-event Phase 0 is in progress. The branch is local and hardware is NO-GO. Demo choice is UNDECIDED. No agents have started. The lead is running the original prebuild checks.

| Feature | Status | Evidence |
|---|---|---|
| Original simulated hub, parser and page approval | SIMULATED | Six baseline tests passed on Linux at be44fe2 |
| Original synthetic prediction experiment | LOCAL TEST | Baseline imported at 22900bf. See BUILD_LOG for the reproduced counts, including eleven wrong answers at 12% noise |
| Finale solver, integer framing and cross-language matcher | NOT BUILT | Contract and fixtures in progress |
| Node A capture, persistent rules and transactional USB uploads | NOT BUILT | DriveLink baseline only |
| Experiment history, fences, human checks and immutable locks | NOT BUILT | Baseline has no experiments |
| Verified saving, restricted MCP and finale stage sentences | NOT BUILT | API and tool contracts in progress |
| Two-node simulator and independent call-button backup | NOT BUILT | Legacy simulator is single-hub |
| Correlated LoRa actions, readback, confirmation screens | NOT BUILT | Upstream has no Polyglot packet type |
| Three-bulb WiZ adapter, failure tests and one-node backup | NOT BUILT | No upstream WiZ sketch |
| Four-step offline web page | NOT BUILT | Legacy page only |
| Real recording importer, held-out evaluator and bench runs | NOT BUILT | Real-remote test NOT DONE. No recordings supplied |
| Clean-copy check, repeated demos, restricted Claude tool audit | NOT BUILT | Final validation pending |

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
