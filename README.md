# Polyglot

Team ARVYO's wHACKiest 2026 Track 1 entry connects an old IR remote to Philips WiZ lights. The finale design gives Claude an MCP interface to run a prediction experiment and propose a rule. A person checks the signal and approves the exact rule. Node A listens for the trigger, and Node B controls the listed bulbs.

**Pre-event build in progress. Hardware NO-GO.** The original Polyglot simulator and the synthetic prediction experiment have separate baseline results. The integrated finale demos still need verification. See the [feature status](docs/STATUS.md) and [build log](docs/BUILD_LOG.md).

## Development setup on Linux

Use a local checkout of the finale-build branch. These commands assume Python 3.12, uv, Git, flock and a host C++ compiler on PATH. The native storage tests also need OpenSSL development headers and libcrypto (libssl-dev on Debian or Ubuntu). Run them in the repository root. The first dependency installation and firmware build require internet access.

```bash
uv venv --python python3.12 .venv-finale
uv pip install --python .venv-finale/bin/python -e '.[dev]' matplotlib
uv venv --python python3.12 .venv-pio
uv pip install --python .venv-pio/bin/python platformio==6.1.19
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio run -d firmware/node -e drivelink -j 2
```

The last command compiles the original DriveLink firmware. The legacy sketch at firmware/polyglot_hub uses conflicting pins. **Do not flash it on a Heltec V3.** Humans operate hardware and record results on the [bench sheet](docs/BENCH.md).

## Evidence and limits

The original experiment uses synthetic encoder outputs. At 4% jitter, with 18, 21 and 28°C taught, it gave 304 correct intermediate predictions, zero wrong answers and 144 abstentions. At 12% jitter with five temperatures taught, it gave eleven wrong answers. No real AC recording was supplied for this build. Real testing follows the [recording guide](docs/RECORDING_GUIDE.md).

A six-byte rule references a separately stored exact code or temperature matcher. The remote reports a command. It cannot measure the room temperature or verify the AC changed state. The two-node design uses unauthenticated LoRa for the link and local Wi-Fi for the bulbs. A LoRa ACK confirms delivery only. Bulb confirmation requires a fresh, matching report from every listed bulb.

## Credits

Nikhil A V, Shreyas R, Koustav Dey and Shaun Nihal are Team ARVYO. Shreyas contributed the DriveLink and IR receiver reference code. The pre-event baseline, dependency versions, teammate contributions and AI coding-tool disclosure are recorded in the [build log](docs/BUILD_LOG.md).
