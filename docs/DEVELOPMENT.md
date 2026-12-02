# Development guide

Read the [architecture](ARCHITECTURE.md) first. Before changing a format, state or safety rule, read the matching section of the [contracts](CONTRACTS.md).

## Set up

Complete the [simulator install](GETTING_STARTED.md#install). For all the tests and firmware builds, you also need:

| Tool | Used for |
|---|---|
| `g++`, `flock`, `sha256sum` and `cmp` | Native tests, build locking and release checks |
| OpenSSL headers and `libcrypto` (`libssl-dev` on Debian and Ubuntu) | Native storage tests |
| Chrome or Chromium | Page test. Set `POLYGLOT_CHROME` if it is not on `PATH` |
| Claude Code 2.1.332 or 2.1.333, with `claude` on `PATH` | Local client checks in the full test suite. They do not run a model |
| PlatformIO 6.1.19 | Firmware builds and DriveLink tests |

```bash
uv venv --python python3.12 .venv-pio
uv pip install --python .venv-pio/bin/python platformio==6.1.19
```

## Find your way around

| Path | Purpose |
|---|---|
| `polyglot/` | Server, MCP server, solver and simulator |
| `web/` | Page in plain HTML, CSS and JavaScript, with no build step |
| `firmware/node/` | Finale and DriveLink firmware |
| `tests/` | Python, browser and native tests, test data and benchmarks |
| `tests/vectors/` | Format examples that Python and C++ must agree on |
| `scripts/` | Simulator, checks, Claude demo and flashing |
| `docs/` | Documentation and published evidence |
| `data/` | Local data, ignored by Git |

### Python modules

| Module in `polyglot/` | Purpose |
|---|---|
| `daemon.py` | Starts the server, orders node events, reconnects and builds the public state |
| `server_api.py` | HTTP routes, access checks and WebSocket |
| `experiments.py` | Captures, locks, checks and experiment history |
| `server_rules.py` | Drafts, approvals, verified saves, deletion, reset and drift |
| `server_store.py` | SQLite storage |
| `server_worker.py` | Runs the solver in a separate process |
| `mcp_server.py` | MCP tools, input checks and response filtering |
| `nlrule.py`, `safety.py` | Offline parser, signal-name checks and a helper for comparing captured codes |
| `hub.py` | Shared hub behaviour and the USB connection |
| `protocol.py` | USB and LoRa formats, limits and validation. Some older helpers are also here |
| `rules.py` | Python matching logic used by the simulator, plus older rule helpers |
| `simhub.py`, `simnode.py` | Simulated hub, nodes, radio and storage |
| `simremote.py`, `simbulbs.py` | Simulated remotes and bulbs |
| `claude_demo.py` | Isolated Claude launcher and its checks |
| `predict/profile.py` | Learns timings and turns captures into bits |
| `predict/solver.py` | Finds explanations and predicts or abstains |
| `predict/matcher.py`, `predict/digest.py` | Matcher format and digests |
| `predict/evaluate.py`, `predict/recordings.py` | Benchmarks and scoring for real recordings |

The [firmware guide](FIRMWARE.md#how-the-firmware-is-organised) covers the C++ code.

## Run tests

Start with the tests for the code you changed:

| Change | Command after `.venv-finale/bin/python -m pytest -q` |
|---|---|
| Solver or matcher | `tests/test_predict_solver.py tests/test_predict_formats.py` |
| Real recording import | `tests/test_recording_evaluation.py` |
| USB or simulator | `tests/test_hub_protocol.py tests/test_hub_serial.py tests/test_hub_simulator.py` |
| Server, experiments or rules | `tests/test_server_api.py tests/test_server_finale.py tests/test_experiment_history.py tests/test_rule_reconciliation.py` |
| MCP, parser or safety | `tests/test_mcp_boundary.py tests/test_core.py` |
| Claude launcher | `tests/test_mcp_boundary.py tests/test_cli_daemon.py` |
| Page or demo flow | `tests/test_web_stage.py tests/test_stage_rehearsal.py` |
| Firmware capture or matching | `tests/capture_native tests/node_runtime` |
| Firmware storage | `tests/storage_native tests/test_simulated_storage_capacity.py` |
| Firmware lights or WiZ | `tests/test_firmware_lights.py tests/wiz_native tests/node_runtime/test_room.py` |

For example:

```bash
.venv-finale/bin/python -m pytest -q tests/test_predict_solver.py tests/test_predict_formats.py
```

Run all the Python and host tests:

```bash
.venv-finale/bin/python -m pytest -q tests firmware/node/tools/outdoor_test/tests
```

Run the DriveLink tests on your computer:

```bash
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio test -d firmware/node -e native
```

The tests use simulators, local test services and compiled host code. **They do not qualify real hardware.**

### Full check

Before a release, run this in a fresh checkout without `secrets.h`:

```bash
scripts/check.sh
```

It stops at the first failure, lists the checks it skipped and prints its output folder. It:

1. checks the setup and reproduces the original prediction experiment;
2. runs the Python, host, browser and DriveLink tests;
3. compares the benchmark results with the published evidence;
4. builds both finale images, plus a two-node image with test settings;
5. checks the radio settings, then looks for secrets and unsafe files in the repository and its Git history.

It never flashes a board or opens a hardware serial port. It also does not run live Claude sessions or bench tests.

### Prediction benchmark

```bash
out=$(mktemp -d)
.venv-finale/bin/python -m polyglot.predict.evaluate synthetic --output "$out/report.json"
echo "$out/report.json"
```

To score real recordings, follow the [recording guide](RECORDING_GUIDE.md). Scoring creates `manifest.freeze.json` next to the input. Do not edit or replace it to get a different result.

**The sealed test has been opened, so it can no longer act as an unseen test.** Keep it as a regression check. If you change the solver, use new data before making a new claim about unseen signals. Do not edit results by hand or change expected results just to make a check pass.

## Rules to keep

1. **Only a person can confirm captures, arm or stop checks, and approve or reject rules.** Do not add these actions to MCP.
2. **Never guess.** If the solver cannot finish its search or settle every bit, it must abstain.
3. **Keep the check signal out of teaching.** The solver must never receive it.
4. **Use the first capture after arming.** Keep failed attempts in the history.
5. **Read back every save.** A lost reply means the result is unknown, and writes must not be repeated automatically.
6. **Never run old actions.** Do not queue them, replay them or run one request twice.
7. **Do not confuse delivery with confirmation.** Only new replies from every listed bulb can produce `confirmed`.
8. **Always show the source.** Simulated results must stay labelled `SIMULATED`.
9. **Keep the daemon on `127.0.0.1`.** Do not add routes that run arbitrary commands, open any URL or read any file path.
10. **Keep code that transmits IR out of the finale firmware.**

## Make common changes

### Add or change an MCP tool

The AC-control branch exposes 14 tools, so adding one is a contract change. Agree on who can use it and update the contract first. Then update:

- the tool, `ROUTES`, its response model and, if needed, its error list in `mcp_server.py`;
- the route, allowed-route list and input checks in `server_api.py`;
- every check for the 14 tools, including those in `claude_demo.py`;
- the access tests, [API reference](API.md) and current presentation documents.

Return only the fields the client needs. Do not pass on unknown fields or error text.

### Change a message or storage format

1. Update the contract and decide how older versions should behave.
2. If the format has shared examples, update them in `tests/vectors/`.
3. Update the Python and C++ code that uses the format, including the simulator.
4. Test invalid, cut-off and oversized input. For storage, test interrupted writes and downgrades too.
5. Run the Python and native tests, then the full check.

Do not change a saved format without a version or migration plan. Old firmware must not bring deleted rules back.

### Change the solver

Update the list of supported explanations at the top of `solver.py` and review `SOLVER_VERSION`. Test cases with several possible answers, not just remotes that work. Report correct, wrong, abstained and unusable results separately. A higher prediction rate does not make up for wrong answers.

### Change the page

Keep the source label, results, failed attempts and full draft text easy to see. The page's content security policy blocks outside scripts, styles, fonts and network requests. Test it at projector size, then run the page and demo tests.

### Change the firmware

Keep the main loop from blocking, and test matching behaviour in both C++ and Python. Build both finale images. Then record any real hardware results in the [bench sheet](BENCH.md), separately from the software results.

## Before you commit

- Run the relevant tests. Before a release, also run `scripts/check.sh`.
- Check `git status` and the diff for passwords, local data and build outputs.
- Update the contract before changing behaviour it defines.
- Update any affected guides. Use the API reference for public interfaces, and the status page only for results you have evidence for.
- Include the command, commit and environment with test evidence. Keep simulated, host and hardware results separate.
- Keep historical documents, but label them clearly.
