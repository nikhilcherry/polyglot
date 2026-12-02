# Polyglot

Polyglot turns a Coolix-compatible AC on and off from a phone using MCP over Bluetooth. Connect to Node A near you to relay commands over LoRa. Connect directly to Node B when you are near the AC. B emits both power commands on GPIO21.

[Open the AC remote](https://polyglot-docs.premortem.tech/ac-remote.html) · [Setup and use](docs/README.md) · [Version 2 release notes](docs/VERSION_2.md)

## Earlier finale release

The finale recorded a hardware NO-GO. Its release checkout passed 574 Python and host tests, 152 DriveLink checks, the public and sealed prediction benchmarks, and all firmware builds. Both simulator demos passed ten consecutive clean runs. Compiled C++ nodes restarted from their own storage and operated three loopback bulbs after the laptop server stopped. See the [feature status](docs/STATUS.md) and [build log](docs/BUILD_LOG.md).

Node A listens for infrared signals from external remotes. On the current `ac-control` branch, **Node activity & maintenance** shows rule storage and lets you read the latest decoded Coolix command and capture count. The reported command describes the remote press. The appliance’s physical state requires a separate observation. [Operator guide](docs/GETTING_STARTED.md#check-a-connected-node)

![The simulated 24°C check shows a 48-bit match on attempt three. The earlier mismatch and already-heard attempt remain visible.](docs/evidence/first-press-comparison.png)

The third check matched all 48 bits. The earlier mismatch and already-heard signal remain on screen and disqualify this experiment from creating a temperature rule. The call-button ending is still available.

## Documentation

| Start here | For |
|---|---|
| [Getting started](docs/GETTING_STARTED.md) | Installation, simulator demos, MCP setup and troubleshooting |
| [Architecture](docs/ARCHITECTURE.md) | How Polyglot works, what it stores and its security limits |
| [API reference](docs/API.md) | MCP tools, HTTP routes, states and errors |
| [Firmware guide](docs/FIRMWARE.md) | Wiring, settings, builds, flashing and pairing |
| [Development guide](docs/DEVELOPMENT.md) | Code layout, tests and how to make changes |

The [documentation index](docs/README.md) lists the contracts, evidence, demo guides and historical documents.

## Development setup on Linux

Run these commands in the `ac-control` checkout to include Coolix support. These commands assume Python 3.12, uv, Git, flock and a host C++ compiler on PATH. The native storage tests also need OpenSSL development headers and libcrypto (libssl-dev on Debian or Ubuntu). The browser test needs Chrome or Chromium on PATH. Set POLYGLOT_CHROME to its executable path if needed. The full verification suite also checks the `claude` executable on PATH, which must be Claude Code 2.1.332 or 2.1.333. The simulator and offline parser run without Claude or provider credentials. The first dependency installation and firmware build require internet access.

```bash
uv venv --python python3.12 .venv-finale
uv pip install --python .venv-finale/bin/python -e '.[dev]'
uv venv --python python3.12 .venv-pio
uv pip install --python .venv-pio/bin/python platformio==6.1.19
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio run -d firmware/node -e drivelink -j 2
```

The last command compiles the original DriveLink firmware. The legacy sketch at firmware/polyglot_hub uses conflicting pins. **Do not flash it on a Heltec V3.** Humans operate hardware and record results on the [bench sheet](docs/BENCH.md).

## Run the simulator

```bash
scripts/run-sim.sh
```

Open the page on this laptop. Its header should say **SIMULATED** and **Node A connected**. The Test remote is independent of the experiment controls. Changing its covered setting sends nothing until you press the send button. [Open Polyglot](http://127.0.0.1:8770)

For a first run, teach **18, 21 and 28°C**, then ask Polyglot what the remote would send for **25°C**. Locking saves its answer before you press 25°C. The check puts the saved bits beside the bits from that first press so you can see exactly where they agree or differ. Once you approve the below-24 rule, a separate **22°C** press should turn on the three simulated lights. The call-button demo skips the temperature experiment entirely.

1. Choose **Start experiment**. Set the teaching temperature to 18°C and click **Request one press**. Set the separate Test remote to 18°C, send one AC press, then confirm the displayed value after release. Request and confirm a second press. Repeat for 21°C and 28°C.
2. Open **Predict & lock**. Choose an untaught temperature, click **Predict** and **Lock prediction**. The journal saves the predicted parts, timestamp and hash.
3. Open **Check** and **Arm first-press check**. Send one press from the Test remote at the chosen temperature. Compare both rows of every part. A wrong or bad first press stays in the journal.
4. Under **Rule**, create the draft “If Amma sets the AC below 24, turn on my light.” Read the covered range and settings, **Stop experiment**, then **Approve & save on Node A**. Once the page shows **ACTIVE ON NODE**, send 22°C from the Test remote and watch the light readback. If the judge checked 22°C, use 23°C for this last press.

For the independent backup, select **Call-button backup**, stop any open experiment, and choose **Teach call button**. Press and release the same button twice, at least 700 ms apart. Draft the call-button rule, approve it, and press the button again. Rule reset and lights-off are separate actions. [Stage runbook](docs/DEMO_RUNBOOK.md)

## Verify the checkout

```bash
scripts/check.sh
```

This runs the original and finale prediction benchmarks, Python and native checks, browser rehearsals, DriveLink suites and firmware builds. It prints the output directory and exits on a failed local check. Human hardware results and live Claude availability are separate. With the simulator running, `scripts/claude-demo.sh --check` checks the actual Claude client against a local endpoint that performs no inference. Its active context and outbound request must expose exactly the 14 Polyglot tools on this branch. The finale release recorded its ten live provider sessions as **UNVERIFIED**. The stage page supports both sentences through **Offline parser, no AI**.

## What the laptop can demonstrate

In the synthetic AC experiment, teach two separate presses each at 18, 21 and 28°C. Choose an untaught whole-number temperature between them. Polyglot freezes the predicted parts and bits before the check. A person arms the check, then the first press counts. A failed or unclear attempt stays in the history. An exact taught call button can also operate the light with the solver disabled. Amma has agreed to use the light as a signal in the demo story.

To run both Linux integration tests, use the command below. The tests start their own loopback services, save through the human approval path and stop the laptop server. The two C++ nodes then restart from separate files. One test presses the call button. The other presses a previously untaught 22°C. Each bulb receives one explicit on request and returns its current state.

```bash
.venv-finale/bin/python -m pytest -q tests/node_runtime/test_room.py
```

## Evidence and limits

The original experiment uses synthetic encoder outputs. At 4% jitter, with 18, 21 and 28°C taught, it gave 304 correct intermediate predictions, zero wrong answers and 144 abstentions. At 12% jitter with five temperatures taught, it gave eleven wrong answers. The finale evaluation returned 928 correct, zero wrong and 4,952 abstentions across 14 conditions. At 8% and 12% noise it abstained on every available target. On a separately sealed synthetic corpus opened after the code freeze, it predicted 82 of 96 targets exactly, gave no wrong answers and abstained on 14. [Synthetic results and per-encoder counts](docs/PREDICTION_RESULTS.md)

The finale prediction benchmark had no real AC recording. Real testing follows the [recording guide](docs/RECORDING_GUIDE.md).

A six-byte rule references a separately stored exact code or temperature matcher. The remote reports a command. It cannot measure the room temperature or verify the AC changed state. The two-node design uses unauthenticated LoRa for the link and local Wi-Fi for the bulbs. A LoRa ACK confirms delivery only. Bulb confirmation requires a fresh, matching report from every listed bulb.

Node storage has 512 normal publication positions, including setup. Interrupted writes can use a position too. When it fills, new teachings and rules are refused. Existing rules can still be deleted or reset, with readback after reboot. Teaching and request identity survive reset. Older firmware disables execution on a store that has used the removal reserve. [Storage contract](docs/CONTRACTS.md)

## Credits

Nikhil A V, Shreyas R, Koustav Dey and Shaun Nihal are Team ARVYO. Shreyas contributed the DriveLink and IR receiver reference code. The pre-event baseline, dependency versions, teammate contributions and AI coding-tool disclosure are recorded in the [build log](docs/BUILD_LOG.md).

The original ideathon deck, [ideathon architecture](docs/archive/IDEATHON_ARCHITECTURE.md) and hack-day plan describe the earlier doorbell, voice and servo proposal. The finale used receive-only IR, two Heltec nodes and explicit WiZ light commands. For that presentation, use the [stage runbook](docs/DEMO_RUNBOOK.md) and [judge answers](docs/JUDGE_QA.md).
