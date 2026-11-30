# Independent software reviews

Six read-only Codex reviewers examined commit `717a9bcd2f9cedd8bf28c9793eb99924db6d8982`. Their findings below are open pending independent validation and fixes. A host timing result qualifies only the software path exercised. The actual radio, USB, flash and bulbs still require a human bench run.

| Area | Observation on the review commit | Evidence |
|---|---|---|
| Autonomous execution | A saved press stops producing bulb commands under sustained USB output backpressure | Same cold-boot images and input produced one set on each of three bulbs with a writable sink and zero with a blocked sink |
| Radio | A newly detected header can be cleared on an even millisecond | The upstream adapter stores a timestamp with its low bit forced to one and subtracts it from the clock before deciding to start a channel check |
| Wi-Fi | A stable link loses readiness for two seconds after a clock wrap | Native component with the same connection event and a wrapped 32-bit clock |
| Matcher decisions | Retained tables that assign different temperatures to one frame produce different simulator and firmware decisions | The native node stopped firing after an unreferenced second table was added. The simulator still fired rule 1 |
| Capture loss | The simulator reports an overflow but its next fence can look healthy | Truncated synthetic press, clean subsequent press, inventory and stop. The server separately invalidates on the overflow |
| First teaching press | The first capture in an experiment can be confirmed without witnessing an independent release | The first accepted raw followed a prior frame by 51 ms. The contract requires 700 ms of silence |
| Ambiguous check | A differing continuation can publish BAD CAPTURE before the final release window closes | The result appeared 110 ms after the second frame |
| Prediction display | A previously solved answer persists after teaching changes its evidence | The live snapshot still showed PREDICTED, while solving again returned ABSTAIN. Lock recomputation prevented an incorrect lock |
| Experiment start | The simulator can assign a partially received opening press to a new experiment | A pre-start inventory reported a busy receiver. The board implementation refuses this start |
| Benchmark control | One duplicate-sequence fixture abstains for missing event metadata | A separate unit test covers genuine duplicate sequences |
| Reset status | A connected node can have cleared its rules while the page still shows ACTIVE | A delayed clear reply exposed both `active/confirmed` and an unknown reset while the node held zero rules |
| Reset and new proposal | A new draft accepted after an uncertain reset disappears at reconciliation | The proposal returned success, then its ID disappeared on reconnect |
| Node readback | A reset preflight that reads disabled execution can leave an old rule publicly active | Error returned to the reset caller while the later public state retained the old status |
| Crash bookkeeping | A saved known trigger can be reported as unexpected after a daemon crash | Restart recovered the active rule and also reported spurious trigger drift |
| Storage lifetime | Delete and clear may be refused when the fixed publication journal is full with rules active | Existing full-store coverage ends with no active rules. The normal deletion path requires another publication |
| Unanswered check | The stage operator cannot stop or switch to exact teaching after arming if no frame arrives | Both requests still returned HTTP 409 after 120 simulated seconds of silence |
| Approval card | The displayed approval identifies a generic light | Approved payload contains a specific action name. The operator should see the destination before approving |
| Retry presentation | A successful retry pushes earlier failure history below the projected check view | The journal retains the failure. The current projection does not expose it at a glance |
| Reboot instruction | The stage steps omit the startup wait before the next press | The node quarantine lasts seven seconds; the bench guide already states it |
| Claude inventory | The exact active context is available before input. The full runtime event follows the first input | Model-bound schemas are observed in the separate no-inference fixture. The live launcher checks its own context before admitting the sentence |
| MCP abstentions | Several actionable, ordinary refusal reasons become a generic message | The page retains the original reasons. The MCP projection omits some known solver phrases |
| Safety description | The original safety page still describes code replay and says the model cannot request immediate action | The finale deliberately allows two named manual light actions and reserves approval of persistent rules for people |

The reviewers used public synthetic data and software fixtures. The interoperability review also exercised a 1,230-byte matcher in all four slots at the 1,023-timing limit. Existing checks passed even where an additional check exposed a defect. No reviewer opened the sealed final signals.
