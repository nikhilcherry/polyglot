# Stage runbook

Hardware GO requires completed human bench evidence for the selected remote, both board builds in use, the actual radio setup and the three bulbs. Until then use a visibly SIMULATED session. Real AC recording results determine the choice of ending. Current choice is UNDECIDED.

## Before the audience arrives

Nikhil owns the laptop and MCP session. Koustav operates the remote and checks its display. Shreyas watches A and B and checks the bulbs. Shaun narrates and invites the judge to choose a temperature and approve the rule. These are proposed roles. Confirm Amma's agreement before involving her or describing a real household test.

Power A from a power bank so unplugging USB leaves the saved rule running. Keep B and the bulbs on the local 2.4 GHz network selected for this build. Use the exact tested Wi-Fi mode, allowlist and build. Verify each bulb reports off and is visible from the back. Check projector mirroring at 60 Hz, suppress notifications and charge everything. Set up the independent call-button backup. Keep the reset and lights-off controls distinct.

After either node reboots, allow at least seven seconds from the later reboot before pressing the remote. A press during startup can be rejected. Wait for readiness, then make a fresh press.

Record the prep time _____ and performance time _____. The two-minute slot is a target pending a human timed run. If teaching takes longer, start the experiment before the presentation and say “We taught these three temperatures before you arrived. This is the same uninterrupted experiment.” Leave its full capture history visible.

## Prediction ending

1. Shaun says “Amma agreed to use her remote to signal to her daughter on another floor.” Koustav starts the experiment before any teaching. For each of 18, 21 and 28°C, ask for that capture, fully cover the emitter while changing the temperature, check the displayed temperature and settings, expose it for the requested press and confirm on the page. Cover it again to leave and return for the second independent press.
2. Invite the judge to choose an untaught integer between the extrema. Keep the remote covered. Nikhil requests a solve and lock. Show the complete bits, part boundaries, timestamp and digest. Say “This is the signal the code predicts. Node A has not heard it during this experiment.” Use that sentence only if the lock succeeded. The digest identifies the committed record.
3. The judge starts CHECK on the page and makes the requested press. Point out the first capture, bit differences and the recorded outcome. Read every failure aloud and keep it visible. A MISMATCH or INVALID: ALREADY HEARD disqualifies this experiment from creating a temperature rule, even after a later MATCH. Switch to the call-button ending. After BAD CAPTURE, the judge can arm a new check only while the experiment still shows RUNNING. If a lost signal stream or restart invalidated it, stop the experiment, verify its status and use the call-button ending. Continue to the temperature rule only after a clean qualifying match. For ABSTAIN, teach the suggested temperature only within a valid experiment or switch to the call button.
4. Ask Claude “If Amma sets the AC below 24, turn on my light.” The page reads “18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered.” The judge checks the destination and range. Stop experiment mode and verify its final sequence before approval. Wait for ACTIVE ON NODE before unplugging.
5. After verified save, disconnect the laptop and keep A powered. The judge presses 22°C with the taught settings. If the judge already chose 22°C for CHECK, use 23°C here so this light trigger is a different untaught command. Shreyas shows A's delivery progress and B's bulb readback. Describe only what happened. A remote signal tells us which command was sent. Each bulb reports its own state.

## Call-button ending

Use the taught exact-code path independently of the solver. Teach two distinct presses of the same supported IR button and name it call_button. Ask “When the call button is pressed, turn on Amma's light.” If using the offline parser, say “Offline parser, no AI.” Read back the exact trigger and action, approve on the page, and wait for the verified node save. Disconnect the laptop and press the call button. Check A, B and all three bulbs.

## Between runs or on failure

Reconnect and read the node inventory. Show any drift. Reset and wait for A to confirm that rules are empty. Taught codes, matchers and history remain available. Separately request bulbs off and wait for all bulbs to confirm. For an unknown save or unknown action result, show the uncertainty. Never treat the LoRa ACK as bulb confirmation. Use a separately tested ONE-NODE BACKUP only after announcing the build switch. If neither hardware route is qualified, use the simulator and keep SIMULATED visible.

### Claude availability on this setup

With the simulator running, open a second terminal and run `scripts/claude-demo.sh --check`. This uses the installed Claude Code 2.1.332 or 2.1.333 client, the real local MCP server and a loopback endpoint that performs no inference. Check for fourteen matching outbound tool schemas on the AC-control branch and zero active agents, plugins, skills or slash commands. The client still lists built-in agent definitions in its catalogue. The active model context and callable tool list are checked separately.

On a human-operated setup with provider access, run one stage sentence per fresh session. For example, run `scripts/claude-demo.sh "If Amma sets the AC below 24, turn on my light"` after the first-press check. The launcher verifies the active context in the new process before submitting the sentence. A person must still read the draft and approve it on the page. A local program with unrestricted HTTP or file access could obtain the page token.

The ten live provider sessions are UNVERIFIED on this laptop. Here, use the page and say “Offline parser, no AI.” The backup sentence is “When the call button is pressed, turn on Amma's light.”
