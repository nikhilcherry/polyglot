# Getting started

This guide gets both demos running in the simulator on Linux. You do not need boards, bulbs, Claude or API keys. For hardware, read the [firmware guide](FIRMWARE.md) first.

## Install

You need Git, Python 3.12 and [uv](https://docs.astral.sh/uv/). The package itself supports Python 3.11 or later, but these instructions use 3.12. The first install needs internet access.

Use a checkout that contains these docs and `scripts/run-sim.sh`. Run every command from its root folder.

```bash
uv venv --python python3.12 .venv-finale
uv pip install --python .venv-finale/bin/python -e '.[dev]'
```

PlatformIO is only needed for firmware and the full checks. See the [development guide](DEVELOPMENT.md#set-up).

## Start the simulator

```bash
scripts/run-sim.sh
```

Open <http://127.0.0.1:8770>. The header should show **SIMULATED** and **Node A connected**. Use `127.0.0.1`, because `localhost` is refused. Press Ctrl+C in the terminal to stop.

| Command | Data folder |
|---|---|
| `scripts/run-sim.sh` | `data/simulated` in the checkout |
| `./run.sh` | `~/.polyglot` |

**The two commands do not share data.** `./run.sh` also creates `.venv-finale` if it is missing and passes any options to the daemon. This guide uses `scripts/run-sim.sh`.

After starting, wait at least seven seconds before a press that should turn on the lights.

## Check a connected node

On the page served by the hardware daemon, check the **PHYSICAL NODE** header, then expand **Node activity & maintenance**. The rule storage line shows the latest node inventory. `ok` and execution enabled `true` mean the node reported its rule engine enabled. `unprovisioned`, `corrupt`, or execution enabled `false` mean rule execution is unavailable. When storage is unprovisioned, you can still teach buttons and record experiments. Saved light rules require provisioning on Node A. A disconnect clears the readbacks. See the [firmware guide](FIRMWARE.md) for serial setup.

Choose **Read AC infrared status**. The receive-only firmware supports this read during an experiment. On older firmware, the separate read can return `busy` while recording. Follow incoming presses in the **Signal journal** and read the AC status after the experiment ends. The receiver reports the number of infrared captures since boot and the timing count for its latest capture. To check a physical remote, point it at Node A, press a button once and read again. A recognized Coolix command shows its hexadecimal code and setting. Captures from other protocols can increase the counters while the latest decoded Coolix code stays unchanged.

An MCP client can read the same receiver data with `ac_status`, including when rule execution is disabled. The decoded command describes what the remote requested. Check the appliance itself to verify its state. [API reference](API.md#mcp-tools)

## Demo 1: call button

This is the shorter demo and does not use prediction.

1. Select **Call-button backup**. If an experiment is open, stop it.
2. Choose **Teach call button**.
3. Choose **Press call button** twice, at least a second apart. Presses less than 700 ms apart do not count as separate.
4. Choose **Draft call-button rule**. Read the draft, then choose **Approve & save on Node A**.
5. Wait for **ACTIVE ON NODE**, then press the call button again.

The activity should go through `heard`, `sent`, `delivered` and `confirmed`. Only `confirmed` means all three simulated bulbs reported that they are on.

## Demo 2: predict an AC signal

You will teach 18, 21 and 28°C, then predict 25°C. **Do not send 25°C before the check.** If Node A has already heard it, you cannot lock that prediction.

1. **Teach.** Choose **Start experiment**. For each temperature, do this twice:
   1. Set the teaching temperature and choose **Request one press**.
   2. Set the separate **Test remote** to the same temperature and choose **Send one AC press**.
   3. Wait for the press to settle, then confirm the temperature.
2. **Predict.** Choose 25°C under **Judge's choice**, then **Predict** and **Lock prediction**. Once the prediction is prepared, you cannot add more teaching data.
3. **Check.** Choose **Arm first-press check**, set the Test remote to 25°C and send **one** press. Wait for `MATCH`.
4. **Draft.** Enter `If Amma sets the AC below 24, turn on my light.` and create the draft. It should say **18–23°C**. It does not cover temperatures below 18°C because you did not teach them.
5. **Approve.** Choose **Stop experiment**, then **Approve & save on Node A**. Wait for **ACTIVE ON NODE**.
6. **Trigger.** Send 22°C from the Test remote. Node A predicted this signal and was never taught it. The bulbs should reach `confirmed`.

If your check used 22°C, trigger the rule with 23°C instead.

Changing the Test remote's temperature in the simulator sends nothing. A real remote usually transmits with every change, so cover its emitter between presses. See the [stage runbook](DEMO_RUNBOOK.md).

### Check results

| Result | Meaning | What to do |
|---|---|---|
| `MATCH` | All bits and parts match | Continue if the experiment has no disqualifying results |
| `MISMATCH` | The complete signal was different | Use the call button or start a new experiment |
| `INVALID: ALREADY HEARD` | Node A heard the signal before the lock | Use the call button or start a new experiment |
| `BAD CAPTURE` | The press was unclear, cut off or interrupted | Retry only if the experiment is still running |
| `ABSTAIN` (when predicting) | The evidence does not settle every bit | Follow the reason shown. If it suggests a temperature, teach that one |

Later matches do not cancel out a `MISMATCH`, `INVALID: ALREADY HEARD` or cancelled check.

## Sentences the offline parser understands

The page parser uses fixed patterns, not AI. It ignores capital letters, extra spaces and a final full stop.

| Pattern | Example |
|---|---|
| Below a temperature | `If Amma sets the AC below 24, turn on my light` |
| Temperature range, including both ends | `If Amma sets the AC between 19 and 22, turn off my light` |
| Taught button | `When the call button is pressed, turn on Amma's light` |

You can use `switch` instead of `turn`, and either `my light` or `Amma's light`. Button rules can start with `when` or `if`. Temperatures can end in `°C`. A range can cover up to 16 temperatures. Anything else returns `unsupported_sentence`.

## Connect an MCP client

Keep the daemon running. The MCP server connects to it and does not start it for you.

The checkout's `.mcp.json` is for clients that support project MCP files. It uses a relative Python path, so start the client from the checkout root. For other clients, use absolute paths:

```json
{
  "mcpServers": {
    "polyglot": {
      "command": "/absolute/path/to/polyglot/.venv-finale/bin/python",
      "args": ["-m", "polyglot.mcp_server"],
      "env": { "POLYGLOT_URL": "http://127.0.0.1:8770" }
    }
  }
}
```

`POLYGLOT_URL` must be `http://127.0.0.1:` followed by a port, with no trailing slash. Your client should show [14 tools on the ac-control branch](API.md#mcp-tools). Try *"List the taught Polyglot signals"* or *"Draft a rule that turns on Amma's light when the call button is pressed."*

A person still has to approve rules on the page. For a demo, do not give the client shell, browser or general HTTP tools. The [security limits](ARCHITECTURE.md#security-limits) explain why.

`scripts/claude-demo.sh --check` checks the pinned Claude Code version without running a model. See the [stage runbook](DEMO_RUNBOOK.md#claude-availability-on-this-setup).

## Daemon options

```bash
.venv-finale/bin/python -m polyglot.daemon [OPTIONS]
```

| Option | Default | Purpose |
|---|---|---|
| `--host` | `127.0.0.1` | No other value is accepted |
| `--port` | `8770` | Page and API port |
| `--data` | `~/.polyglot` | Data folder |
| `--serial` | None (simulator) | Node A's serial port. **Using this connects to hardware** |

To start with empty data, choose a new folder:

```bash
.venv-finale/bin/python -m polyglot.daemon --data data/fresh-run
```

This keeps your existing experiment history. If you change the port, change `POLYGLOT_URL` too.

## Troubleshooting

| Problem | Cause and fix |
|---|---|
| `Set up .venv-finale using README.md.` | Follow the install steps above |
| `address already in use` | Another program is using the port. Stop it if it is an old daemon, or choose another `--port` **and** `--data` folder |
| `database is locked` | Another daemon is using this data folder. Stop it or choose another folder. Do not delete the database |
| The page returns `forbidden` | Use `http://127.0.0.1:PORT`, not `localhost` or a LAN address |
| Buttons return `forbidden` after a restart | Reload the page to get the new token |
| MCP says `Polyglot unavailable` | Start the daemon and check `POLYGLOT_URL`. If you were making a change, check its status before retrying |
| MCP says `Unexpected Polyglot response` | Check that the URL points to Polyglot and that both programs use the same version |
| `release_remote` | Release the button, wait at least a second and try again |
| A capture is `ambiguous` | Wait, then request a new capture. Do not guess its temperature |
| `already_heard` when locking | Choose another untaught temperature or start a new experiment |
| The experiment is `invalid` | Read the reason, stop the experiment, then start a new one. The old one stays in the history |
| `clean_prediction_check_required` | Temperature rules need a clean check. Use the call button or start a new experiment |
| `stop_experiment_first` | Stop the experiment before approving. A temperature rule must also come from the current experiment |
| The rule is active, but a press does nothing | Wait seven seconds after startup, stop any experiment, check for drift, and make a fresh press after a pause |
| The action stops at `delivered` | Node B received it, but the bulbs are not confirmed. Wait for the result, then check the bulbs |
| A save or action is `unknown` | Reconnect and check its status. **Do not assume that it failed** |
| `store_error` | Check the disk and folder permissions, and the node's storage status. Keep the data for diagnosis. After fixing a server database error, restart the daemon |

See the [API error list](API.md#errors) for more codes.
