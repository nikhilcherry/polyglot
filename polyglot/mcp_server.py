"""The seventeen local Polyglot tools, served over MCP stdio."""
from __future__ import annotations

import asyncio
import os
import re
from typing import Annotated, Literal

import aiohttp
from fastmcp import FastMCP
from fastmcp.exceptions import ToolError
from pydantic import AfterValidator, BaseModel, ConfigDict, Field, TypeAdapter, field_validator

from . import protocol
from .safety import trigger_name

Temperature = Annotated[int, Field(strict=True, ge=-32768, le=32767)]
Name = Annotated[str, Field(pattern=r"^[a-z][a-z0-9_]{0,47}$", max_length=48)]
Light = Literal["amma_light_on", "amma_light_off"]
Id = Annotated[str, Field(pattern=r"^[0-9a-f]{32}$", max_length=32)]
Hash = Annotated[str, Field(pattern=r"^[0-9a-f]{64}$", max_length=64)]
RuleId = Annotated[int, Field(strict=True, ge=1, le=32)]
LookupId = Annotated[str, Field(pattern=r"^(?:[0-9a-f]{32}|[1-9]|[12][0-9]|3[0-2])$", max_length=32)]
ActionId = Annotated[str, Field(pattern=r"^[0-9a-f]{16}$", max_length=16)]
Source = Literal["SIMULATED", "HARDWARE"]


class Below(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    below: Temperature


class Bounds(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    min: Temperature
    max: Temperature


class Signal(BaseModel):
    name: Name
    captures: Annotated[int, Field(ge=0, le=2)]
    status: Literal["waiting", "learned", "different_codes", "already_taught", "interrupted",
                    "ambiguous", "unsupported_code"]


class Request(BaseModel):
    temperature: Temperature
    status: Literal["waiting", "captured", "ambiguous", "confirmed", "interrupted"]
    seq: int | None


class Taught(BaseModel):
    temperature: Temperature
    complete: bool
    seqs: list[int]


class Solution(BaseModel):
    temperature: Temperature
    status: Literal["PREDICTED", "ABSTAIN"]
    next_temperature: Temperature | None = None
    reason: str | None = None

    @field_validator("reason")
    @classmethod
    def public_reason(cls, value, info):
        # Give actionable advice without relaying free-form upstream errors.
        if value is None:
            return None
        if value == f"{info.data.get('temperature')}°C was already taught.":
            return "Choose an untaught temperature. This temperature was already taught."
        if value in {
            "The taught temperature range is too wide.",
            "Two temperatures sent the same signal, so check the labels.",
            "The predicted signal matches a taught temperature.",
            "Two captures were too close together to be separate presses.",
            "No supported number pattern fits the taught temperatures. Check the labels.",
            "Some changing bits have no supported explanation. Check the labels and that only the temperature changed.",
        }:
            return value
        for prefix, public in (
            ("Teach at least three", "Teach at least three different temperatures."),
            ("More than one supported explanation", "The explanations predict different signals."),
            ("Only temperatures between", "Choose an untaught temperature inside the taught range."),
            ("The two presses", "The two training presses disagree. Teach them again."),
            ("The captures are noisy", "The captures are noisy or unsupported."),
            ("Each temperature needs", "Each temperature needs two separate confirmed presses."),
            ("The search limit", "The solver could not finish the complete search."),
            ("The component limit", "The solver could not finish the complete search."),
            ("The time limit", "The solver could not finish the complete search."),
            ("Search time limit", "The solver could not finish the complete search."),
            ("Prediction worker unavailable", "The prediction worker is unavailable."),
        ):
            if value.startswith(prefix):
                return public
        return "The solver abstained. Review the training captures and the reason on the page."


class Lock(BaseModel):
    temperature: Temperature
    lock_hash: Hash
    seq: int


class Attempt(BaseModel):
    status: Literal["arming", "armed", "closing", "finished"]
    result: Literal["MATCH", "MISMATCH", "BAD CAPTURE", "INVALID: ALREADY HEARD"] | None
    seq: int | None


class CancelledAttempt(BaseModel):
    status: Literal["cancelled"]
    result: None
    seq: None
    reason: Literal["stopped_before_first_press"]


class Prediction(BaseModel):
    id: Id
    status: Literal["starting", "running", "invalid", "stopped"]
    lock: Lock | None
    locks: list[Lock]
    solution: Solution | None
    attempts: dict[Hash, list[Attempt | CancelledAttempt]]


class Heard(BaseModel):
    seq: int
    capture_loss: bool
    overflow: bool
    temperature: Temperature | None


class Experiment(Prediction):
    heard: list[Heard] = Field(default_factory=list)
    reason: str | None = None

    @field_validator("reason")
    @classmethod
    def public_reason(cls, value):
        reasons = {"connection_lost", "daemon_restart", "daemon_stopped", "sequence_or_boot_changed",
                   "reconnected", "capture_after_stop_fence"}
        return value if value is None or value in API_ERRORS or value in reasons else "experiment_invalid"

    taught: list[Taught]
    request: Request | None
    stopped: bool
    training_frozen: bool


class Row(BaseModel):
    temperature: Temperature
    source: Literal["taught", "predicted"]


class Rule(BaseModel):
    id: Id | RuleId
    rule_id: RuleId | None = None
    draft_id: Id | None = None
    source: Literal["MCP", "Human page", "Offline parser, no AI"]
    status: Literal["pending", "saving", "active", "rejected", "failed", "drift", "deleting",
                    "deleted", "unverified"]
    outcome: Literal["confirmed", "unknown", "disproved", "human_rejected", "disconnected"] | None
    trigger: Name | None = None
    range: Bounds | None = None
    action: Light
    rows: list[Row] | None = None
    readback: str

    @field_validator("readback")
    @classmethod
    def check_readback(cls, value, info):
        # Bind the exact server read-back to the already validated canonical fields.
        d = info.data
        direction = d["action"].rsplit("_", 1)[1] if "action" in d else None
        if d.get("trigger") and not d.get("range"):
            expected = f"When {d['trigger'].replace('_', ' ')} is pressed, turn the light {direction}."
            if value == expected:
                return value
        elif (bounds := d.get("range")) and not d.get("trigger"):
            expected = f"Turn the light {direction} for {bounds.min}–{bounds.max}°C, using the AC settings you taught."
            if value in (expected, f"{expected} Temperatures below {bounds.min} aren't covered."):
                return value
        raise ValueError("Invalid read-back.")


class Activity(BaseModel):
    utc: Annotated[str, Field(pattern=r"^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9:.+Z-]{8,26}$")] | None = None
    kind: Literal["fire", "error", "rx"]
    source: Source
    stage: Literal["heard", "sent", "delivered", "confirmed", "failed", "unknown"] | None = None
    rule: int | None = None
    action: Literal[240, 241] | None = None
    request_id: ActionId | None = None
    repeat: bool | None = None
    error: str | None = None

    @field_validator("error")
    @classmethod
    def public_error(cls, value):
        return value if value in protocol.ERRORS or value is None else "unavailable"


def public_drift(reason: str) -> str:
    if reason in {"node_storage_unavailable", "node_execution_disabled", "reset_outcome_unknown"}:
        return reason
    # These are identifiers generated from bounded node slots and rule IDs.
    if re.fullmatch(r"(?:unexpected_(?:codes|matchers)_slot_|unknown_node_rule_)[0-9]{1,2}"
                    r"|(?:codes|matchers)_slot_[0-9]{1,2}_changed|rule_[0-9]{1,2}_different_or_missing", reason):
        return reason
    return "unrecognized_inventory_difference"


class AcCode(BaseModel):
    state: Annotated[str, Field(pattern=r"^0x[0-9A-F]{6}$")]
    power: Literal["off", "cool", "other"]
    temperature: Annotated[int, Field(strict=True, ge=17, le=30)] | None


class Ac(BaseModel):
    last_seen: AcCode | None
    captures: int
    last_timing_count: int


DriftReason = Annotated[str, AfterValidator(public_drift)]


# Each route projects its own success envelope. Unknown nested fields, including
# codes, raw timings, solver profiles and page-only data, are never serialized.
ROUTES = {
    "list_signals": ("GET", "/api/signals", {"signals": list[Signal]}),
    "learn_signal": ("POST", "/api/learn", {"learning": Signal}),
    "experiment_start": ("POST", "/api/experiment/start", {"experiment": Experiment}),
    "experiment_request_capture": ("POST", "/api/experiment/capture", {"request": Request}),
    "experiment_status": ("GET", "/api/experiment", {"experiment": Experiment | None}),
    "experiment_solve": ("POST", "/api/experiment/solve", {"solution": Solution}),
    "prediction_lock": ("POST", "/api/prediction/lock", {"lock": Lock}),
    "prediction_status": ("GET", "/api/prediction", {"prediction": Prediction | None}),
    "propose_rule": ("POST", "/api/rules/propose", {"draft": Rule}),
    "rule_status": ("GET", "/api/rules", {"rules": list[Rule], "drafts": list[Rule], "drift": list[DriftReason]}),
    "delete_rule": ("POST", "/api/rules/delete", {"rule": Rule}),
    "recent_activity": ("GET", "/api/activity", {"activity": list[Activity]}),
    "send_signal": ("POST", "/api/send", {"request_id": ActionId}),
    "ac_status": ("GET", "/api/ac", {"ac": Ac}),
}
SCHEMAS = {name: {key: TypeAdapter(kind) for key, kind in fields.items()}
           for name, (_, _, fields) in ROUTES.items()}
API_ERRORS = set(protocol.ERRORS) | set("""
    abstained already_heard bad_action capture_crossed_lock capture_pending capture_request_mismatch
    check_pending clean_prediction_check_required draft_not_found draft_state draft_state_or_digest
    experiment_busy experiment_state forbidden lock_changed lock_digest_mismatch lock_fence_changed
    lock_required name_unavailable_or_experiment_running node_busy_or_unavailable node_storage_unavailable
    presses_disagree_or_ambiguous readback_conflict release_remote reset_pending_retry rule_not_verified start_fence
    stop_experiment_first stop_fence temperature_complete training_frozen trigger_changed uncovered_range
    unclassifiable_prefix unknown_signal unsupported_code different_codes
""".split())
ERROR_HELP = {
    "abstained": "Read experiment_status for the reason and any suggested teaching temperature. Do not guess.",
    "bad_code": "Teach a supported fixed IR button.",
    "unsupported_code": "Teach a supported fixed IR button.",
    "different_codes": "Release and press the same button twice.",
    "reset_pending_retry": "Wait for Node A to reconnect and confirm the reset, then retry the proposal.",
    "release_remote": "Release the remote and wait for settled silence.",
    "unknown_signal": "Teach the exact button first.",
    "unknown_result": "The outcome is unknown. Check status before taking another action.",
    "clean_prediction_check_required": "A person must check a locked prediction on the page.",
    "uncovered_range": "Choose a range the confirmed training covers.",
}

mcp = FastMCP("polyglot", mask_error_details=True, instructions=(
    "Report the source label. A person confirms each capture on the page. Code solves the prediction. "
    "Report ABSTAIN and its reason without guessing. A person starts the final check. "
    "Read the exact draft read-back. Only a person approves on the page. Only active means saved. "
    "For the AC, heard means this node's receiver saw its own LED send the right code. It does not prove "
    "that the AC responded, so ask the person. "
    "An action request ID means admitted; use recent_activity to see whether all lights confirmed."
))


def origin():
    url = os.environ.get("POLYGLOT_URL", "http://127.0.0.1:8770")
    match = re.fullmatch(r"http://127\.0\.0\.1:([1-9][0-9]{0,4})", url)
    if not match or int(match[1]) > 65535:
        raise ToolError("Polyglot needs an HTTP origin on 127.0.0.1 with an explicit port.")
    return url


async def _call(tool: str, **data) -> dict:
    method, path, _ = ROUTES[tool]
    args = {"params": data} if method == "GET" else {"json": data}
    try:
        async with aiohttp.ClientSession(headers={"X-Polyglot-Client": "mcp"}, trust_env=False,
                                         cookie_jar=aiohttp.DummyCookieJar(),
                                         timeout=aiohttp.ClientTimeout(total=70)) as session:
            async with session.request(method, origin() + path, allow_redirects=False, **args) as r:
                if r.content_type != "application/json" or 300 <= r.status < 400:
                    raise ValueError("unexpected response")
                body = bytearray()
                async for chunk in r.content.iter_chunked(65536):
                    if len(body) + len(chunk) > 2**20:
                        raise ValueError("response too large")
                    body.extend(chunk)
                payload = protocol.loads_strict(bytes(body))
                if type(payload.get("simulated")) is not bool:
                    raise ValueError("missing source")
                source = "SIMULATED" if payload["simulated"] else "HARDWARE"
                if payload.get("source") != source:
                    raise ValueError("inconsistent source")
                if r.status != 200 or payload.get("ok") is not True:
                    code = payload.get("error")
                    if type(code) is not str or code not in API_ERRORS:
                        code = "request_refused"
                    hint = ERROR_HELP.get(code, "Check the Polyglot page for the current state.")
                    raise ToolError(f"{source} {code}: {hint}")
                out = {"ok": True, "simulated": payload["simulated"], "source": source}
                for field, schema in SCHEMAS[tool].items():
                    item = schema.validate_python(payload[field], strict=True)
                    out[field] = schema.dump_python(item, exclude_unset=True, mode="json")
                return out
    except (asyncio.TimeoutError, aiohttp.ClientError):
        raise ToolError("Polyglot unavailable. A mutation may have an unknown outcome; check status.") from None
    except (ValueError, TypeError, KeyError, RecursionError):
        raise ToolError("Unexpected Polyglot response. Check the local daemon and its version.") from None


def _trigger(name):
    try:
        return trigger_name(name)
    except ValueError as e:
        raise ToolError(str(e)) from None


@mcp.tool
async def list_signals() -> dict:
    """List taught button names and the status of the current two-press lesson."""
    return await _call("list_signals")


@mcp.tool
async def learn_signal(name: Name) -> dict:
    """Ask for two separate presses of the same supported IR button. Teach an exact trigger."""
    return await _call("learn_signal", name=_trigger(name))


@mcp.tool
async def experiment_start() -> dict:
    """Start monitoring all captures before teaching. Keep the remote covered while changing settings."""
    return await _call("experiment_start")


@mcp.tool
async def experiment_request_capture(temperature: Temperature) -> dict:
    """Request one press. The person checks the displayed temperature and confirms it on the page."""
    return await _call("experiment_request_capture", temperature=temperature)


@mcp.tool
async def experiment_status() -> dict:
    """Inspect confirmed teaching, pending captures, locks, and attempts."""
    return await _call("experiment_status")


@mcp.tool
async def experiment_solve(temperature: Temperature) -> dict:
    """Solve for an untaught integer inside the taught interval. Report any abstention without guessing."""
    return await _call("experiment_solve", temperature=temperature)


@mcp.tool
async def prediction_lock(temperature: Temperature) -> dict:
    """Freeze the prediction before hearing the target. A person starts the final check on the page."""
    return await _call("prediction_lock", temperature=temperature)


@mcp.tool
async def prediction_status() -> dict:
    """Read lock hashes and the outcomes of human-initiated checks."""
    return await _call("prediction_status")


@mcp.tool
async def propose_rule(action: Light, trigger: Name | None = None, range: Below | Bounds | None = None) -> dict:
    """Draft one light rule. Specify a taught trigger or a range (inclusive min/max or exclusive below).
    Read the server's exact read-back to the person and ask them to approve on the page."""
    if (trigger is None) == (range is None):
        raise ToolError("Supply exactly one taught trigger or temperature range.")
    if isinstance(range, Bounds) and not range.min <= range.max < range.min + 16:
        raise ToolError("Supply an ordered inclusive range of at most sixteen temperatures.")
    condition = {"trigger": _trigger(trigger)} if trigger is not None else {"range": range.model_dump()}
    return await _call("propose_rule", action=action, **condition)


@mcp.tool
async def rule_status(id: LookupId | None = None) -> dict:
    """List draft and saved rule states, optionally filtered by a draft ID or numeric rule ID as text."""
    return await _call("rule_status", **({"id": id} if id is not None else {}))


@mcp.tool
async def delete_rule(id: RuleId) -> dict:
    """Remove a verified active rule by its numeric ID, and report the confirmed outcome."""
    return await _call("delete_rule", id=id)


@mcp.tool
async def recent_activity() -> dict:
    """Read recent reception, delivery, failure and light-confirmation stages."""
    return await _call("recent_activity")


@mcp.tool
async def send_signal(name: Light) -> dict:
    """Request the configured lights on or off. Check recent_activity for the confirmed result."""
    return await _call("send_signal", name=name)


@mcp.tool
async def ac_status() -> dict:
    """Read Node A's last observed Coolix code, capture count since boot and last capture length."""
    return await _call("ac_status")


def main():
    mcp.run(transport="stdio", show_banner=False)


if __name__ == "__main__":
    main()
