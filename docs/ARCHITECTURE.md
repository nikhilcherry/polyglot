# Architecture

Polyglot turns a press on an ordinary IR remote into a light action. Claude, or another MCP client, can help set up a rule, but **it is not involved when a rule runs**. Node A holds approved rules and can run them with the laptop disconnected.

This page describes the design and the [contracts](CONTRACTS.md) define its formats and limits. The physical Node A receiver and dashboard are working. End-to-end radio delivery and bulb readback still need verification. [Version 2 bench results](VERSION_2.md#what-works-today)

## Overview

```mermaid
flowchart LR
  subgraph Laptop["Laptop: setup only"]
    C["MCP client"] -->|stdio| M["MCP server<br/>14 tools"]
    P["Person at the page"] -->|"HTTP + WebSocket<br/>human token"| D
    M -->|"HTTP on 127.0.0.1"| D["Daemon"]
    D <--> Q[("SQLite")]
    D --> W["Solver worker"]
  end
  R["IR remote"] -->|IR| A["Node A<br/>capture + rules"]
  D <-->|"USB JSON lines"| A
  A <-->|"LoRa: FIRE / ACK / RESULT"| B["Node B"]
  B <-->|"local Wi-Fi, UDP"| L["1–3 WiZ bulbs"]
```

| Part | Does | Does not |
|---|---|---|
| **MCP server** | Checks tool inputs, calls the daemon, and returns only approved response fields | Talk to a node, approve rules or label captures |
| **Daemon** | Orders node events, records experiments, manages drafts and checks node saves | Accept connections from other machines |
| **Solver worker** | Predicts a signal or builds a matcher in a separate process, using only confirmed teaching data | See the signal used for the check |
| **Node A** | Captures IR, stores triggers and rules, matches presses and requests actions | Transmit IR, solve patterns or compute checksums |
| **Node B** | Checks each request, records its ID, controls the bulbs and reads them back | Run the same request twice or queue work for later |

Without `--serial`, the daemon uses `SimHub`. It simulates both nodes, the radio, the remotes and the bulbs behind the same `Hub` interface as `SerialHub`. Everything it reports is labelled `SIMULATED`.

In the one-node backup build, Node A controls the bulbs itself and LoRa is not used. It is a separate firmware image, so the nodes never switch to it automatically.

## Two ways to trigger a light

### Exact button

Teach a supported button with two matching presses at least 700 ms apart. Node A stores its decoded code. This path does not use the solver, which makes it the independent backup demo.

| Protocol | Supported lengths (bits) |
|---|---|
| NEC, SAMSUNG | 32 |
| LG | 28 |
| PANASONIC | 48 |
| SONY | 12, 15, 20 |

### Temperature range

AC remotes usually send their full settings with each press, so each temperature has a different signal. Polyglot learns a few temperatures and tries to work out the ones in between.

```mermaid
sequenceDiagram
  actor H as Person
  participant D as Daemon
  participant A as Node A
  participant S as Solver
  H->>D: Start experiment
  D->>A: experiment_start
  loop Two presses at each of 3 or more temperatures
    H->>D: Request a capture (an MCP client can also do this)
    H->>A: Press the remote
    A->>D: Numbered raw capture
    H->>D: Confirm the temperature
  end
  D->>S: Confirmed teaching data + target
  S-->>D: Predicted bits, or ABSTAIN
  D->>A: First fence
  D->>D: Check every earlier capture, then save the prediction
  D->>A: Second fence
  D->>D: Publish the lock
  H->>D: Arm the check
  H->>A: Press the target temperature
  A->>D: First capture after arming
  D-->>H: MATCH, MISMATCH, BAD CAPTURE or ALREADY HEARD
```

The target must be an untaught whole number between the lowest and highest taught temperatures.

#### How the solver decides

1. **Find the timing.** It learns pulse-distance timing windows using integer arithmetic. Both presses at each temperature must give identical bits.
2. **List the explanations.** An explanation has one number field of 4–8 bits that changes with temperature. It can also include copied or inverted fields, and sum or XOR checksums. Together, its parts must explain every bit that changed.
3. **Require agreement.** It predicts only if every supported explanation gives the same signal. At least one must also be a complete explanation with no overlaps or circular dependencies. Otherwise, or if the search runs out of time or steps, it abstains.

"Every explanation" means every explanation **of the kinds listed above**. A remote that uses something else, such as a CRC or a clock field, may be unsupported. A prediction is still not proof, so each temperature rule also needs a clean check. The full list is at the top of [`solver.py`](../polyglot/predict/solver.py).

#### What the lock shows

- Node A numbers every capture, including unknown signals. Gaps, reboots, lost connections and overflows invalidate a running experiment.
- Before locking, the daemon checks every capture so far. It refuses if the predicted signal was already heard or if any capture cannot be read.
- The prediction is saved between two fences. If the capture stream changes between them, the lock is refused.
- The check uses the **first** capture after arming. Failed attempts stay in the history.

The claim is limited to this: **Node A had not heard that signal during this experiment.** The SHA-256 digest can reveal a change to the saved record when compared with a trusted copy. It does not prove who made the record or when.

A temperature rule needs at least one `MATCH`. Any `MISMATCH`, `INVALID: ALREADY HEARD` or cancelled check disqualifies the experiment, even after a later match. After `BAD CAPTURE`, you can retry only if the experiment is still running.

## Saving a rule

```mermaid
stateDiagram-v2
  [*] --> pending: draft created
  pending --> rejected: person rejects
  pending --> saving: person approves
  saving --> active: node readback matches
  saving --> failed: readback disproves the save
  active --> drift: node differs from record
  drift --> active: node matches again
  active --> deleting: delete requested
  deleting --> deleted: readback confirms removal
```

Drafts cannot be edited. Each has a digest covering its action, trigger and readback text. For a temperature rule, it also covers the range and matcher. To change something, create a new draft.

When a person approves a draft, the daemon:

1. checks the draft's digest, and checks that Node A is healthy and not in an experiment;
2. records the draft as `saving` before writing to the node;
3. stores the trigger on Node A if needed and reads it back;
4. writes the six-byte rule and reads that back too.

Only a matching readback makes a rule `active`. **If a reply is lost, the result stays unknown until a readback settles it.** The daemon does not automatically repeat the write. This diagram shows the main path. If a node becomes unhealthy, an active rule can go back to `saving` with an unknown outcome until the daemon can check it. While disconnected or during an unresolved reset, the API shows active rules as `unverified`. That status is display-only.

A rule is six bytes, `[1, id, trigger, dest, action, 1]`:

| Field | Values |
|---|---|
| First and last bytes | Always `1` (version and flags) |
| `id` | 1–32 |
| `trigger` | 1–32 for an exact code, 33–36 for a matcher |
| `dest` | `2` in the two-node build, `1` in the one-node build |
| `action` | `240` turns the lights on, `241` turns them off |

The trigger data is stored separately, so the full rule takes more than six bytes. The daemon chooses the destination. MCP clients cannot.

## Running a rule

```mermaid
sequenceDiagram
  participant R as Remote
  participant A as Node A
  participant B as Node B
  participant L as Bulbs
  R->>A: IR press
  A->>A: Wait for 700 ms of silence, choose the lowest matching rule ID
  A->>B: FIRE with a new request ID
  B->>A: LoRa ACK
  B->>B: Save the request ID and read it back
  B->>L: Check each bulb, send the state, read it back
  B->>A: RESULT
```

- Node A never fires rules during an experiment.
- Holding a button extends the wait, so one long press causes at most one action.
- Request IDs only increase, and Node B saves each one before it contacts the bulbs. This prevents old requests from running again after a reboot.
- Both nodes wait seven seconds after starting before they handle actions.

| Stage | Meaning |
|---|---|
| `heard` | The request was accepted for processing. Manual actions also use this stage |
| `sent` | The LoRa request was transmitted |
| `delivered` | Node B acknowledged the request. **This says nothing about the bulbs** |
| `confirmed` | Every listed bulb reported the requested state in a new reply |
| `failed` | A failure was reported. If it happened after a bulb command, some bulbs may have changed |
| `unknown` | The outcome cannot be determined |

The one-node build has no LoRa delivery. Even `confirmed` covers only what the bulbs report, not the light they emit. The remote's signal cannot show whether the AC responded or what the room temperature is.

## What is stored where

| Where | What |
|---|---|
| Server: `server-simulated.sqlite3` or `server-hardware.sqlite3` in the `--data` folder | Taught signals, drafts, experiments, raw captures, locks, attempts and the latest 300 activity entries |
| Simulated nodes: `simulated-nodes/` in the same folder | Simulated node storage, kept separate from the server database |
| Real nodes: 128 KiB `polyglot` flash partition | Triggers, rules and request-ID records |

One daemon at a time can use a server database. If a database write fails, the API returns `store_error` until you fix the cause and restart the daemon.

Reset clears the node's rules and the server's drafts. It keeps taught signals, trigger data, experiment history and request IDs. **It does not turn the lights off.**

Node A has 512 normal storage positions, including setup. Interrupted writes can use them too. Once they run out, it refuses new triggers and rules, but you can still delete or reset existing rules. Firmware that predates this removal format refuses to run rules from a store that has used it.

## Who can do what

| Action | MCP client | Person on the page |
|---|:---:|:---:|
| Start experiments and request captures | ✓ | ✓ |
| Confirm a capture's temperature | – | ✓ |
| Solve and lock a prediction | ✓ | ✓ |
| Arm the check or stop the experiment | – | ✓ |
| Create a draft | ✓ | ✓ |
| Approve or reject a draft | – | ✓ |
| Delete one active rule | ✓ | ✓ |
| Reset all rules and drafts | – | ✓ |
| Turn the lights on or off now | ✓ | ✓ |

The page column shows what its token allows through the API. Not every action has a button.

### Security limits

- The daemon listens only on `127.0.0.1` and checks the `Host` and `Origin` headers. The page token changes each time the daemon starts.
- **The approval limit applies to the MCP tools, not to other software on the laptop.** A program with general HTTP access can read the page token. For the demo, the MCP client should have only the Polyglot tools.
- MCP clients can turn the lights on or off and delete active rules without approval. Approval is required to **save a rule**.
- LoRa and WiZ messages are not authenticated. MAC, address and request-ID checks catch mix-ups, but do not stop an attacker.
- **Use Polyglot only with harmless lights, and with everyone's agreement.** Do not use it for locks, heating, medical equipment or emergency alerts.

## Main design choices

| Choice | Why | Cost |
|---|---|---|
| Abstain when explanations disagree | A wrong answer is worse than no answer | Some remotes or temperatures get no prediction |
| Store complete signals on Node A | Matching stays simple and exact | A rule covers at most 16 temperatures |
| Receive IR but never send it | Polyglot cannot replay commands to appliances | It can only act on the bulbs |
| Read back every save | A lost reply is never reported as a success | Some results stay unknown until the node reconnects |
| Never queue old actions | A light cannot change unexpectedly after an outage | A person has to press again |
