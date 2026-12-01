# API reference

Polyglot has two interfaces:

- **MCP** for AI clients. It has 13 tools and returns only approved fields.
- **Local HTTP and WebSocket** for the page. Some actions require the page's human token.

Both use the daemon at `http://127.0.0.1:8770` by default. The [contracts](CONTRACTS.md) define the USB, LoRa and storage formats.

## MCP tools

The server uses stdio. Start it with `.venv-finale/bin/python -m polyglot.mcp_server`. Setup is in [Getting started](GETTING_STARTED.md#connect-an-mcp-client).

| Tool | Input | What it does |
|---|---|---|
| `list_signals` | – | Lists taught buttons and any unfinished lesson |
| `learn_signal` | `name` | Starts a two-press lesson for one button |
| `experiment_start` | – | Starts recording every capture |
| `experiment_request_capture` | `temperature` | Requests one teaching press. A person confirms it on the page |
| `experiment_status` | – | Shows captures, teaching progress, locks and attempts |
| `experiment_solve` | `temperature` | Predicts a signal or abstains |
| `prediction_lock` | `temperature` | Solves again and locks the prediction |
| `prediction_status` | – | Shows locks and check results |
| `propose_rule` | `action`, plus `trigger` **or** `range` | Creates a draft. **It does not save a rule** |
| `rule_status` | `id` (optional) | Shows drafts, rules and drift |
| `delete_rule` | `id` | Deletes a verified active rule, **without page approval** |
| `recent_activity` | – | Shows signals received, action stages and errors |
| `send_signal` | `name` | Turns the lights on or off now, **without page approval**. It does not send IR |

MCP clients cannot confirm captures, arm or stop checks, approve or reject drafts, reset rules, use the parser, or press simulated buttons.

### Inputs

| Field | Rules |
|---|---|
| `temperature` | Whole number from −32768 to 32767. The target must be untaught and within the taught range. The solver and rules have tighter limits |
| `learn_signal` `name`, `trigger` | 1–48 lowercase letters, digits or underscores, starting with a letter. Light action names are reserved |
| `action`, `send_signal` `name` | `amma_light_on` or `amma_light_off` |
| `range` | `{"below": 24}` **or** `{"min": 18, "max": 23}`. `min` and `max` are included, but `below` is not. The resulting range must be taught and cover at most 16 temperatures |
| `delete_rule` `id` | Whole number from 1 to 32 |
| `rule_status` `id` | 32-character draft ID, or rule ID as text |

A button rule:

```json
{"action": "amma_light_on", "trigger": "call_button"}
```

A temperature rule, which needs a [clean check](ARCHITECTURE.md#what-the-lock-shows):

```json
{"action": "amma_light_on", "range": {"below": 24}}
```

If you taught 18–28°C, this covers **18–23°C**. Read the returned `readback` to the person and ask them to approve it on the page.

### Responses

Every successful tool response includes `ok`, `simulated` and `source`:

```json
{"ok": true, "simulated": true, "source": "SIMULATED", "signals": []}
```

`source` is `SIMULATED` or `HARDWARE`. Each tool also returns the field below:

| Tool | Field |
|---|---|
| `list_signals` | `signals` |
| `learn_signal` | `learning` |
| `experiment_start`, `experiment_status` | `experiment` |
| `experiment_request_capture` | `request` |
| `experiment_solve` | `solution` |
| `prediction_lock` | `lock` |
| `prediction_status` | `prediction` |
| `propose_rule` | `draft` |
| `rule_status` | `rules`, `drafts` and `drift` |
| `delete_rule` | `rule` |
| `recent_activity` | `activity` |
| `send_signal` | `request_id` |

MCP responses leave out raw timings, predicted bits, decoded codes and solver profiles. Errors look like `SIMULATED release_remote: …`. Unrecognised error codes become `request_refused`.

`send_signal` only confirms that a request was accepted. Find its `request_id` in `recent_activity` to see whether the bulbs reached `confirmed`.

## HTTP API

This API is for the page and local tests. It is not a remote or public API.

### Access

Every request needs the exact `Host` for the daemon, such as `127.0.0.1:8770`. If `Origin` is sent, it must match too.

| Client | What it needs |
|---|---|
| Page, reading | No token. The WebSocket also needs the exact `Origin` |
| Page, `POST` | Exact `Origin` and the token from the page in `X-Polyglot-Human` |
| MCP | `X-Polyglot-Client: mcp`, without `Origin` or a human token. Only the MCP routes below are allowed |

A `POST` body must be a JSON object of at most 2,048 bytes, sent as `application/json` without compression. Use `{}` when there is no input. Extra fields, duplicate keys and decimals are refused. Only `GET /api/rules` accepts a query parameter, `id`.

**The token is not a login.** Any local program that can load the page can read it. It changes when the daemon restarts.

### Routes used by MCP

The page can use these too.

| Route | Body | MCP tool |
|---|---|---|
| `GET /api/signals` | – | `list_signals` |
| `POST /api/learn` | `{name}` | `learn_signal` |
| `POST /api/experiment/start` | `{}` | `experiment_start` |
| `POST /api/experiment/capture` | `{temperature}` | `experiment_request_capture` |
| `GET /api/experiment` | – | `experiment_status` |
| `POST /api/experiment/solve` | `{temperature}` | `experiment_solve` |
| `POST /api/prediction/lock` | `{temperature}` | `prediction_lock` |
| `GET /api/prediction` | – | `prediction_status` |
| `POST /api/rules/propose` | `{action, trigger}` or `{action, range}` | `propose_rule` |
| `GET /api/rules` or `GET /api/rules?id=ID` | – | `rule_status` |
| `POST /api/rules/delete` | `{id}` | `delete_rule` |
| `GET /api/activity` | – | `recent_activity` |
| `POST /api/send` | `{name}` | `send_signal` |

### Page-only routes

| Route | Body | What it does |
|---|---|---|
| `POST /api/experiment/confirm` | `{request_id, seq, temperature}` | Confirms one exact capture |
| `POST /api/experiment/stop` | `{}` | Stops the experiment and settles or cancels an open check |
| `POST /api/prediction/check` | `{}` | Arms a check for the selected lock |
| `POST /api/drafts/{id}/approve` | `{}` | Saves the draft to Node A and verifies it |
| `POST /api/drafts/{id}/reject` | `{}` | Rejects a pending draft |
| `POST /api/reset` | `{}` | Clears rules and drafts, then verifies that the node has no rules |
| `POST /api/parse` | `{text}` | Creates a draft from [a supported sentence](GETTING_STARTED.md#sentences-the-offline-parser-understands) of up to 300 characters |
| `POST /api/sim/press` | `{temperature}` or `{button}` | Presses a simulated remote. Not available with hardware |

Simulated temperatures go from 16 to 30. Buttons are `call_button`, `ac_power_off`, `ac_mode`, `ac_fan` and `unknown_remote`.

### Page and history routes

MCP clients cannot use these:

| Route | Returns |
|---|---|
| `GET /` | The page, including its token |
| `GET /api/state` | The full public state. Unlike the other API routes, it has no `ok` field |
| `GET /ws` | A WebSocket that sends the same state at once and after each change. It is only for updates, not commands |
| `GET /api/history` | A list of experiments |
| `GET /api/history/{id}` | One experiment. Viewing it does not change the current one |

The state contains `simulated`, `source`, `connected`, `build`, `signals`, `drafts`, `rules`, `experiment`, `activity` and `drift`.

### Responses

Other API routes return `ok`, `simulated` and `source` with their result, or an error:

```json
{"ok": false, "simulated": true, "source": "SIMULATED", "error": "unsupported_sentence"}
```

| HTTP status | Meaning |
|---|---|
| `400` | Invalid input |
| `403` | Request not allowed |
| `404` | Route or experiment not found |
| `409` | Not possible in the current state |
| `503` | Node or storage unavailable, or the result is unknown |

**After a `503` or timeout, check the state before repeating a change. It may have worked.**

## States

| Item | States |
|---|---|
| Button lesson | `waiting`, `learned`, `different_codes`, `already_taught`, `interrupted`, `ambiguous` |
| Experiment | `starting`, `running`, `stopped`, `invalid` |
| Capture request | `waiting`, `captured`, `confirmed`, `ambiguous`, `interrupted` |
| Check attempt | `arming`, `armed`, `closing`, `finished`, `cancelled` |
| Check result | `MATCH`, `MISMATCH`, `BAD CAPTURE`, `INVALID: ALREADY HEARD`, or `null` when there is no result |
| Draft or rule | `pending`, `rejected`, `saving`, `active`, `failed`, `drift`, `deleting`, `deleted`, `unverified` |
| Rule outcome | `confirmed`, `unknown`, `disproved`, `human_rejected`, `disconnected`, or `null` before a decision |
| Action stage | `heard`, `sent`, `delivered`, `confirmed`, `failed`, `unknown` |

Only `active` with the outcome `confirmed` means the save has been verified. Only the `confirmed` action stage means every listed bulb reported the requested state. See [Running a rule](ARCHITECTURE.md#running-a-rule).

A `saving` or `deleting` result can change after a reconnection. Check it again instead of retrying straight away.

## Errors

These are the errors you are most likely to see. [`protocol.py`](../polyglot/protocol.py) lists every node error.

### Experiments

| Error | Meaning |
|---|---|
| `experiment_state` | The current experiment does not allow this action |
| `experiment_busy` | An experiment is already open |
| `start_fence`, `stop_fence` | The experiment could not start or stop cleanly |
| `capture_pending` | A capture request or check is still open |
| `capture_request_mismatch` | The confirmation does not match the capture request |
| `presses_disagree_or_ambiguous` | The presses differ or cannot be separated |
| `temperature_complete` | This temperature already has two confirmed presses |
| `training_frozen` | A prediction has been prepared, so teaching has ended |
| `release_remote` | The receiver is busy or needs more silence |
| `capture_loss` | The capture record could not be verified as complete |
| `experiment_not_found` | There is no experiment with this ID |

### Predictions

| Error | Meaning |
|---|---|
| `abstained` | The solver refused to predict. Check the experiment for the reason |
| `already_heard` | Node A heard this signal before the lock |
| `unclassifiable_prefix` | An earlier capture could not be read, so the signal cannot be ruled out |
| `lock_required` | Lock a prediction first |
| `lock_changed` | The selected lock changed before the check was armed |
| `lock_fence_changed`, `capture_crossed_lock` | Captures changed during locking |
| `lock_digest_mismatch` | The lock failed its integrity check |
| `clean_prediction_check_required` | The experiment needs a match and no disqualifying results |

### Rules and nodes

| Error | Meaning |
|---|---|
| `unknown_signal` | Teach this button first |
| `name_unavailable_or_experiment_running` | The name is taken, or an experiment is running |
| `uncovered_range` | The range is invalid, not fully taught or too large |
| `draft_not_found` | There is no draft with this ID |
| `draft_state`, `draft_state_or_digest` | The draft is not pending, or it changed |
| `trigger_changed` | The taught code no longer matches the draft |
| `stop_experiment_first` | The required experiment is still running or is no longer current |
| `rule_not_verified` | The rule is not active or does not match the node |
| `readback_conflict` | The node does not contain what was expected |
| `reset_pending_retry` | An earlier reset must be settled first |
| `node_busy_or_unavailable` | A reset cannot run during an experiment or while the node is unhealthy |
| `node_storage_unavailable` | The node is unhealthy, or a reset is unsettled |
| `full` | There is no free slot, rule ID or normal storage position |
| `timeout`, `disconnected`, `unavailable` | The node did not answer or cannot act. A change may still have worked |
| `unknown_result` | The result is not known yet |
| `store_error` | Server or node storage failed |

### Requests

| Error | Meaning |
|---|---|
| `bad_request` | Invalid body, field, query or HTTP method, or the route does not exist |
| `bad_action` | Unsupported light action |
| `unsupported_sentence` | The parser does not support this sentence, or the button is not taught |
| `forbidden` | Wrong host, origin, client or token |
| `simulator_only` | This action only works in the simulator |
