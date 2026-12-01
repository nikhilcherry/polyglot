# Polyglot documentation

New here? Read the [project README](../README.md), run the simulator with [Getting started](GETTING_STARTED.md), then read [Architecture](ARCHITECTURE.md).

## Guides and reference

| Document | Use it to |
|---|---|
| [Getting started](GETTING_STARTED.md) | Install, run both demos in the simulator, connect an MCP client, fix common problems |
| [Architecture](ARCHITECTURE.md) | Understand the parts, the data flow, what is stored where and who is trusted to do what |
| [API reference](API.md) | Look up the 13 MCP tools, HTTP routes, states and error codes |
| [Firmware guide](FIRMWARE.md) | Look up board wiring, builds, settings, pairing and flashing |
| [Development guide](DEVELOPMENT.md) | Find code, run the right tests and change a shared format safely |
| [Contracts](CONTRACTS.md) | Check exact formats and rules. **If another document disagrees with it, the contracts win** |
| [Safety](SAFETY.md) | See what the finale may control. The later sections of that file are historical |

## Evidence

| Document | Contents |
|---|---|
| [Status](STATUS.md) | What has been verified, and how, for each feature |
| [Prediction results](PREDICTION_RESULTS.md) | Synthetic benchmark scores, including abstentions |
| [Review results](REVIEW_RESULTS.md) | Independent review findings and their fixes |
| [Bench sheet](BENCH.md) | Hardware tests for people to run and record |
| [Recording guide](RECORDING_GUIDE.md) | How to collect and score real remote recordings |
| [Build log](BUILD_LOG.md) | Build history, dependencies, prior work and AI-tool disclosure |

## Presenting

Use the [stage runbook](DEMO_RUNBOOK.md) to run the demo and [judge answers](JUDGE_QA.md) to prepare for questions.

## Historical

These describe the earlier ideathon proposal (433 MHz doorbells, IR replay, voice and servos). The finale does not work this way.

- [Ideathon architecture](archive/IDEATHON_ARCHITECTURE.md) and its [diagram](architecture.png)
- [Hack-day plan](HACKDAY_PLAN.md)
- [Deck sources](SOURCES.md) and the [deck](../deck/ARVYO_Track1.pdf)
- The sketch in `firmware/polyglot_hub`. **Do not flash it on a Heltec V3**, because its pins conflict with the board.

## Terms

| Term | Meaning |
|---|---|
| **Node A** | Heltec V3 board that receives IR, stores rules and decides when one fires |
| **Node B** | Heltec V3 board that receives A's LoRa request and controls the bulbs |
| **Daemon** | The laptop server, `polyglot.daemon` |
| **Exact trigger** | One taught button, stored as a decoded code |
| **Matcher** | A table of complete signals, one for each temperature in a rule's range |
| **Part** | One section of an IR signal. Long AC signals can have several |
| **Profile** | The timing windows and part layout used to turn raw timings into bits |
| **Capture** | One received signal, numbered by Node A during an experiment |
| **Fence** | A reply from Node A that marks an exact point in the capture stream |
| **Lock** | A prediction saved before its check, with a SHA-256 digest |
| **Abstain** | Refuse to predict because the evidence does not settle every bit |
| **Draft** | A proposed rule that is not saved on a node |
| **Drift** | A difference between the node's storage and the server's records |
| **Epoch** | A nonzero pairing number shared by both nodes |
