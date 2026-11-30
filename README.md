# Polyglot

Team ARVYO's wHACKiest 2026 Track 1 entry connects an old IR remote to Philips WiZ lights. The finale design gives Claude an MCP interface to run a prediction experiment and propose a rule. A person checks the signal and approves the exact rule. Node A listens for the trigger, and Node B controls the listed bulbs.

**Pre-event build in progress. Hardware NO-GO.** Local tests have exercised both approved rules across two compiled C++ nodes and three loopback bulbs. The four-step stage page and the final clean-checkout review are still in progress. See the [feature status](docs/STATUS.md) and [build log](docs/BUILD_LOG.md).

## Development setup on Linux

Use a local checkout of the finale-build branch. These commands assume Python 3.12, uv, Git, flock and a host C++ compiler on PATH. The native storage tests also need OpenSSL development headers and libcrypto (libssl-dev on Debian or Ubuntu). Run them in the repository root. The first dependency installation and firmware build require internet access.

```bash
uv venv --python python3.12 .venv-finale
uv pip install --python .venv-finale/bin/python -e '.[dev]'
uv venv --python python3.12 .venv-pio
uv pip install --python .venv-pio/bin/python platformio==6.1.19
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio run -d firmware/node -e drivelink -j 2
```

The last command compiles the original DriveLink firmware. The legacy sketch at firmware/polyglot_hub uses conflicting pins. **Do not flash it on a Heltec V3.** Humans operate hardware and record results on the [bench sheet](docs/BENCH.md).

## What the laptop can demonstrate

In the synthetic AC experiment, teach two separate presses each at 18, 21 and 28°C. Choose an untaught whole-number temperature between them. Polyglot freezes the predicted parts and bits before the check. A person arms the check, then the first press counts. A failed or unclear attempt stays in the history. An exact taught call button can also operate the light with the solver disabled. Amma has agreed to use the light as a signal in the demo story.

To run both Linux integration tests, use the command below. The tests start their own loopback services, save through the human approval path and stop the laptop server. The two C++ nodes then restart from separate files. One test presses the call button. The other presses a previously untaught 22°C. Each bulb receives one explicit on request and returns its current state.

```bash
.venv-finale/bin/python -m pytest -q tests/node_runtime/test_room.py
```

## Evidence and limits

The original experiment uses synthetic encoder outputs. At 4% jitter, with 18, 21 and 28°C taught, it gave 304 correct intermediate predictions, zero wrong answers and 144 abstentions. At 12% jitter with five temperatures taught, it gave eleven wrong answers. No real AC recording was supplied for this build. Real testing follows the [recording guide](docs/RECORDING_GUIDE.md).

A six-byte rule references a separately stored exact code or temperature matcher. The remote reports a command. It cannot measure the room temperature or verify the AC changed state. The two-node design uses unauthenticated LoRa for the link and local Wi-Fi for the bulbs. A LoRa ACK confirms delivery only. Bulb confirmation requires a fresh, matching report from every listed bulb.

## Credits

Nikhil A V, Shreyas R, Koustav Dey and Shaun Nihal are Team ARVYO. Shreyas contributed the DriveLink and IR receiver reference code. The pre-event baseline, dependency versions, teammate contributions and AI coding-tool disclosure are recorded in the [build log](docs/BUILD_LOG.md).
