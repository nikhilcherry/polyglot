"""Polyglot finale wire formats (docs/CONTRACTS.md revision 2): USB JSON lines and LoRa payloads.

Everything here is pure (no I/O) and strict: unknown versions, extra fields, duplicate JSON keys,
booleans in integer fields, floats, truncated input and noncanonical encodings are rejected.
The same validators are used by the host (`hub.py`) and by the simulated node (`simnode.py`), so the
simulator exercises the real codec.

The LEGACY block at the bottom (`Code`, `Signal`, `encode`, `decode`) belongs to the pre-finale
RF/IR/servo design. It is kept only so modules that have not been rewritten yet still import;
nothing in the finale path uses it. The lead should delete it once daemon/nlrule/safety are replaced.
"""
from __future__ import annotations

import json
import re
from dataclasses import asdict, dataclass, field
from typing import Any


# --------------------------------------------------------------------------- limits & constants
WIRE_VERSION = 1
MAX_REQUEST_BYTES = 512          # laptop -> node line, excluding the terminator
MAX_NODE_LINE_BYTES = 16384      # node -> laptop line, excluding the terminator
MAX_REQ_ID = 2**31 - 1
MAX_MATCHER_BYTES = 1246
MAX_MATCHER_CHUNK = 176
MAX_TIMINGS = 1023
MAX_MS = 2**53 - 1
U32 = 2**32 - 1
ACTIONS = (240, 241)             # bulbs on / bulbs off. Nothing can send IR.
CODE_SLOTS = range(1, 33)
MATCHER_SLOTS = range(33, 37)
RULE_IDS = range(1, 33)
TRIGGER_SLOTS = range(1, 37)

ERRORS = (
    "bad_json", "line_too_long", "bad_request", "unknown_op", "bad_version", "bad_slot", "bad_code",
    "bad_rule", "missing_trigger", "in_use", "busy", "full", "bad_offset", "bad_length", "bad_checksum",
    "bad_matcher", "store_error", "unavailable", "capture_loss", "timeout", "disconnected", "unknown_result",
)

STAGES = ("heard", "sent", "delivered", "confirmed", "failed", "unknown")

HEX32 = re.compile(r"[0-9a-f]{32}\Z")
HEX16 = re.compile(r"[0-9a-f]{16}\Z")
HEX64 = re.compile(r"[0-9a-f]{64}\Z")
HEXDATA = re.compile(r"(?:[0-9a-f]{2})+\Z")
FIXED_PROTOCOLS = {"NEC": (32,), "SAMSUNG": (32,), "LG": (28,), "PANASONIC": (48,), "SONY": (12, 15, 20)}


class ProtocolError(ValueError):
    """A wire-format violation. `.code` is one of ERRORS; `.req` is the recoverable request id if any."""

    def __init__(self, code: str, detail: str = "", req: int | None = None) -> None:
        assert code in ERRORS, code
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code, self.detail, self.req = code, detail, req


# --------------------------------------------------------------------------- strict JSON
def _no_dups(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    d: dict[str, Any] = {}
    for k, v in pairs:
        if k in d:
            raise ValueError("duplicate key")
        d[k] = v
    return d


def _reject_const(_: str) -> Any:
    raise ValueError("non-finite number")


def _reject_float(_: str) -> Any:
    raise ValueError("float")


def loads_strict(text: str | bytes) -> dict[str, Any]:
    """Parse one JSON object: no duplicate keys, no floats, no NaN/Infinity, no trailing data."""
    try:
        if isinstance(text, bytes):
            text = text.decode("utf-8")  # strict: invalid UTF-8 is an error
        obj = json.loads(text, object_pairs_hook=_no_dups, parse_float=_reject_float,
                         parse_constant=_reject_const)
    except (ValueError, RecursionError, UnicodeDecodeError) as e:
        raise ProtocolError("bad_json", str(e)[:60]) from None
    if not isinstance(obj, dict):
        raise ProtocolError("bad_json", "not an object")
    return obj


def is_int(v: Any, lo: int = 0, hi: int = U32) -> bool:
    return type(v) is int and lo <= v <= hi  # `type is int` excludes bool


def dumps(obj: dict[str, Any]) -> str:
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=True, allow_nan=False)


def recover_req(obj: Any) -> int | None:
    if isinstance(obj, dict):
        r = obj.get("req")
        if is_int(r, 1, MAX_REQ_ID):
            return r
    return None


def recover_req_from_line(line: bytes) -> int | None:
    """Best-effort `req` from a line that failed validation (for an ok:false reply)."""
    try:
        return recover_req(loads_strict(line))
    except ProtocolError:
        return None


# --------------------------------------------------------------------------- line framing
class LineSplitter:
    """Split a byte stream into LF-terminated lines with a hard length cap.

    An overlong line is discarded through its LF (never buffered, never partially delivered) and is
    reported once as ("overlong", b""). CRLF is accepted. Memory is bounded by `max_len`.
    """

    def __init__(self, max_len: int) -> None:
        self.max_len = max_len
        self._buf = bytearray()
        self._discarding = False

    def feed(self, data: bytes) -> list[tuple[str, bytes]]:
        out: list[tuple[str, bytes]] = []
        for b in data:
            if b == 0x0A:
                if self._discarding:
                    self._discarding = False
                    out.append(("overlong", b""))
                else:
                    line = bytes(self._buf)
                    if line.endswith(b"\r"):
                        line = line[:-1]
                    out.append(("line", line))
                self._buf.clear()
            elif self._discarding:
                continue
            else:
                self._buf.append(b)
                if len(self._buf) > self.max_len and not (len(self._buf) == self.max_len + 1 and b == 13):
                    self._discarding = True
                    self._buf.clear()
        return out

    def reset(self) -> None:
        self._buf.clear()
        self._discarding = False


# --------------------------------------------------------------------------- IR codes & rules
def validate_code(code: Any) -> dict[str, Any]:
    """{proto,bits,value}: known fixed decoded protocol only (no UNKNOWN / hash / overflow / zero bits)."""
    if not isinstance(code, dict) or set(code) != {"proto", "bits", "value"}:
        raise ProtocolError("bad_code", "shape")
    proto, bits, value = code["proto"], code["bits"], code["value"]
    if not isinstance(proto, str) or proto not in FIXED_PROTOCOLS:
        raise ProtocolError("bad_code", "proto")
    if not is_int(bits, 1, 64) or bits not in FIXED_PROTOCOLS[proto]:
        raise ProtocolError("bad_code", "bits")
    nibbles = (bits + 3) // 4
    if not isinstance(value, str) or not re.fullmatch(r"0x[0-9A-F]{%d}" % nibbles, value):
        raise ProtocolError("bad_code", "value")
    if int(value, 16) >> bits:
        raise ProtocolError("bad_code", "high bits set")
    return {"proto": proto, "bits": bits, "value": value}


def validate_rule(rule: Any, *, dest: int | None = None) -> list[int]:
    """[1, id, trigger, dest, action, 1]. `dest` (if given) is the build's only valid destination."""
    if not isinstance(rule, list) or len(rule) != 6 or not all(is_int(x, 0, 255) for x in rule):
        raise ProtocolError("bad_rule", "shape")
    op, rid, trig, d, act, flags = rule
    if op != 1 or flags != 1:
        raise ProtocolError("bad_rule", "op/flags")
    if rid not in RULE_IDS:
        raise ProtocolError("bad_rule", "id")
    if trig == 0:
        raise ProtocolError("missing_trigger")
    if trig not in TRIGGER_SLOTS:
        raise ProtocolError("bad_rule", "trigger")
    if act not in ACTIONS:
        raise ProtocolError("bad_rule", "action")
    if d not in (1, 2) or (dest is not None and d != dest):
        raise ProtocolError("bad_rule", "dest")
    return list(rule)


# --------------------------------------------------------------------------- requests
_SESSION = "session"


def _req_hex32(v: Any, code: str = "bad_request") -> str:
    if not isinstance(v, str) or not HEX32.match(v):
        raise ProtocolError(code)
    return v


def _check_matcher_begin(m: dict[str, Any]) -> None:
    if not is_int(m["slot"], 0, 255) or m["slot"] not in MATCHER_SLOTS:
        raise ProtocolError("bad_slot")
    if not is_int(m["length"], 0, 10**9) or not 1 <= m["length"] <= MAX_MATCHER_BYTES:
        raise ProtocolError("bad_length")
    if not isinstance(m["sha256"], str) or not HEX64.match(m["sha256"]):
        raise ProtocolError("bad_checksum")


def _check_matcher_frame(m: dict[str, Any]) -> None:
    _req_hex32(m["upload"])
    if not is_int(m["offset"], 0, MAX_MATCHER_BYTES):
        raise ProtocolError("bad_offset")
    d = m["data"]
    if not isinstance(d, str) or not HEXDATA.match(d) or not 1 <= len(d) // 2 <= MAX_MATCHER_CHUNK:
        raise ProtocolError("bad_length")


def _check_code_put(m: dict[str, Any]) -> None:
    if not is_int(m["slot"], 0, 255) or m["slot"] not in CODE_SLOTS:
        raise ProtocolError("bad_slot")
    validate_code(m["code"])


def _check_rule_put(m: dict[str, Any]) -> None:
    validate_rule(m["rule"])


def _check_rule_del(m: dict[str, Any]) -> None:
    if not is_int(m["id"], 0, 255) or m["id"] not in RULE_IDS:
        raise ProtocolError("bad_rule", "id")


def _check_action(m: dict[str, Any]) -> None:
    if not is_int(m["action"], 0, 255) or m["action"] not in ACTIONS:
        raise ProtocolError("bad_request", "action must be 240 or 241")


def _check_exp(m: dict[str, Any]) -> None:
    _req_hex32(m["experiment"])


def _check_upload(m: dict[str, Any]) -> None:
    _req_hex32(m["upload"])


# op -> (extra required fields, checker)
REQUEST_FIELDS: dict[str, tuple[frozenset[str], Any]] = {
    "hello": (frozenset(), None),
    "list": (frozenset(), None),
    "experiment_start": (frozenset({"experiment"}), _check_exp),
    "experiment_stop": (frozenset({"experiment"}), _check_exp),
    "code_put": (frozenset({"slot", "code"}), _check_code_put),
    "matcher_begin": (frozenset({"slot", "length", "sha256"}), _check_matcher_begin),
    "matcher_frame": (frozenset({"upload", "offset", "data"}), _check_matcher_frame),
    "matcher_commit": (frozenset({"upload"}), _check_upload),
    "rule_put": (frozenset({"rule"}), _check_rule_put),
    "rule_del": (frozenset({"id"}), _check_rule_del),
    "rules_clear": (frozenset(), None),
    "action_run": (frozenset({"action"}), _check_action),
    "ac_status": (frozenset(), None),
}
OPS = tuple(REQUEST_FIELDS)
WRITE_OPS = frozenset({"experiment_start", "experiment_stop", "code_put", "matcher_begin", "matcher_frame", "matcher_commit", "rule_put",
                       "rule_del", "rules_clear", "action_run"})
# Verified writes get 5 s; fences and the hello handshake get 8 s; everything else 3 s.
VERIFIED_WRITE_OPS = frozenset({"experiment_start", "experiment_stop", "code_put", "matcher_commit", "rule_put", "rule_del", "rules_clear"})
FENCE_OPS = frozenset({"hello", "list", "experiment_start", "experiment_stop"})
# Allowed while an experiment is running (no writes, no automation).
EXPERIMENT_OPS = frozenset({"hello", "list", "ac_status", "experiment_stop"})


def request_timeout(op: str) -> float:
    if op in FENCE_OPS:
        return 8.0
    if op in VERIFIED_WRITE_OPS:
        return 5.0
    return 3.0


def parse_request(line: bytes | str) -> dict[str, Any]:
    """Node-side strict validation of one command line (<=512 bytes). Raises ProtocolError.

    The error carries `.req` when the request id was recoverable so the node can send ok:false.
    """
    raw = line.encode() if isinstance(line, str) else line
    if len(raw) > MAX_REQUEST_BYTES:
        raise ProtocolError("line_too_long")
    m = loads_strict(raw)
    req = recover_req(m)

    def bad(code: str, detail: str = "") -> ProtocolError:
        return ProtocolError(code, detail, req)

    if req is None:
        raise bad("bad_request", "req")
    op = m.get("op")
    if not isinstance(op, str) or op not in REQUEST_FIELDS:
        raise bad("unknown_op")
    need, check = REQUEST_FIELDS[op]
    allowed = need | {"req", "op", _SESSION}
    if _SESSION not in m or not isinstance(m[_SESSION], str) or not HEX32.match(m[_SESSION]):
        raise bad("bad_request", "session")
    if set(m) != allowed:
        raise bad("bad_request", "fields")
    if check:
        try:
            check(m)
        except ProtocolError as e:
            raise ProtocolError(e.code, e.detail, req) from None
    return m


def encode_request(op: str, req: int, session: str, **fields: Any) -> bytes:
    """Host-side: build one validated command line. Refuses anything the node would refuse."""
    m = {"req": req, "op": op, _SESSION: session, **fields}
    line = (dumps(m) + "\n").encode("ascii")
    if not is_int(req, 1, MAX_REQ_ID):
        raise ProtocolError("bad_request", "req")
    parse_request(line[:-1])  # same validator the node uses
    return line


# --------------------------------------------------------------------------- replies & events
def _is_hex32(v: Any) -> bool:
    return isinstance(v, str) and bool(HEX32.match(v))


def _is_request_id(v: Any) -> bool:
    return (isinstance(v, str) and bool(HEX16.fullmatch(v)) and int(v[:8], 16) != 0
            and int(v[8:], 16) != 0)


def _fence_ok(m: dict[str, Any]) -> bool:
    return (_is_hex32(m.get("boot")) and is_int(m.get("seq"), 0, U32) and is_int(m.get("now_ms"), 0, MAX_MS)
            and type(m.get("receiver_idle")) is bool and type(m.get("capture_loss")) is bool)


def _ok_hello(m: dict[str, Any]) -> bool:
    return (m["version"] == WIRE_VERSION and type(m["version"]) is int and m["node"] == "A"
            and _is_hex32(m["boot"]) and is_int(m["seq"], 0, U32) and type(m["simulated"]) is bool
            and m["build"] in ("two-node", "one-node") and m["capture_idle_us"] == 50_000
            and type(m["capture_capable"]) is bool and is_int(m["generation"], 0, U32)
            and m["store_state"] in ("ok", "unprovisioned", "corrupt")
            and type(m["execution_enabled"]) is bool and (not m["execution_enabled"] or m["store_state"] == "ok"))


def _ok_list(m: dict[str, Any]) -> bool:
    if not (_fence_ok(m) and is_int(m["generation"], 0, U32) and m["store_state"] in ("ok", "unprovisioned", "corrupt")
            and type(m["execution_enabled"]) is bool and (not m["execution_enabled"] or m["store_state"] == "ok")):
        return False
    if m["experiment"] is not None and not _is_hex32(m["experiment"]):
        return False
    if not isinstance(m["codes"], list) or len(m["codes"]) > 32:
        return False
    for c in m["codes"]:
        if not (isinstance(c, dict) and set(c) == {"slot", "code"} and is_int(c["slot"], 1, 32)):
            return False
        try:
            validate_code(c["code"])
        except ProtocolError:
            return False
    if not isinstance(m["matchers"], list) or len(m["matchers"]) > 4:
        return False
    for x in m["matchers"]:
        if not (isinstance(x, dict) and set(x) == {"slot", "sha256"} and is_int(x["slot"], 33, 36)
                and isinstance(x["sha256"], str) and HEX64.match(x["sha256"])):
            return False
    if not isinstance(m["rules"], list) or len(m["rules"]) > 32:
        return False
    for r in m["rules"]:
        try:
            validate_rule(r)
        except ProtocolError:
            return False
    code_slots = {x["slot"] for x in m["codes"]}
    matcher_slots = {x["slot"] for x in m["matchers"]}
    return (len(code_slots) == len(m["codes"]) and len(matcher_slots) == len(m["matchers"])
            and len({r[1] for r in m["rules"]}) == len(m["rules"])
            and all(r[2] in code_slots | matcher_slots for r in m["rules"]))


def _ac_code(v: Any) -> bool:
    return isinstance(v, str) and re.fullmatch(r"0x[0-9A-F]{6}", v) is not None


def _ok_ac_status(m: dict[str, Any]) -> bool:
    return ((m["seen"] is None or _ac_code(m["seen"]))
            and is_int(m["captures"], 0, U32) and is_int(m["last_count"], 0, MAX_TIMINGS))


def _ok_legacy_ac_reply(m: dict[str, Any]) -> bool:
    return (is_int(m["send"], 0, U32)
            and m["result"] in ("none", "listening", "heard", "different", "nothing")
            and (m["state"] is None or _ac_code(m["state"]))
            and (m["send"] == 0) == (m["state"] is None) == (m["result"] == "none"))


REPLY_FIELDS: dict[str, tuple[frozenset[str], Any]] = {
    "hello": (frozenset({"version", "node", "boot", "seq", "simulated", "build", "capture_idle_us",
                         "capture_capable", "generation", "store_state", "execution_enabled"}), _ok_hello),
    "list": (frozenset({"codes", "matchers", "rules", "experiment", "generation", "store_state",
                        "execution_enabled", "boot", "seq", "now_ms", "receiver_idle", "capture_loss"}), _ok_list),
    "experiment_start": (frozenset({"boot", "seq", "now_ms", "receiver_idle", "capture_loss"}), _fence_ok),
    "experiment_stop": (frozenset({"boot", "seq", "now_ms", "receiver_idle", "capture_loss"}), _fence_ok),
    "code_put": (frozenset({"slot", "code"}), lambda m: is_int(m["slot"], 1, 32) and _try(validate_code, m["code"])),
    "matcher_begin": (frozenset({"upload"}), lambda m: _is_hex32(m["upload"])),
    "matcher_frame": (frozenset({"next"}), lambda m: is_int(m["next"], 1, MAX_MATCHER_BYTES)),
    "matcher_commit": (frozenset({"slot", "sha256"}),
                       lambda m: is_int(m["slot"], 33, 36) and isinstance(m["sha256"], str) and bool(HEX64.match(m["sha256"]))),
    "rule_put": (frozenset({"rule"}), lambda m: _try(validate_rule, m["rule"])),
    "rule_del": (frozenset({"id"}), lambda m: is_int(m["id"], 1, 32)),
    "rules_clear": (frozenset({"rules"}), lambda m: m["rules"] == []),
    "action_run": (frozenset({"request_id"}), lambda m: _is_request_id(m["request_id"])),
    "ac_status": (frozenset({"seen", "captures", "last_count"}), _ok_ac_status),
}


def _try(fn: Any, arg: Any) -> bool:
    try:
        fn(arg)
        return True
    except ProtocolError:
        return False


def validate_reply(op: str, m: dict[str, Any], *, req: int, session: str) -> dict[str, Any]:
    """Check a node reply and return the current wire representation, or raise ProtocolError.

    ok:false replies must carry a fixed error code. ok:true replies must have exactly the documented fields.
    """
    if (m.get("ev") != "reply" or not is_int(m.get("req"), 1, MAX_REQ_ID)
            or m["req"] != req or m.get(_SESSION) != session):
        raise ProtocolError("bad_request", "reply identity")
    if type(m.get("ok")) is not bool:
        raise ProtocolError("bad_json", "ok")
    if not m["ok"]:
        if set(m) != {"ev", "req", "session", "ok", "error"} or m["error"] not in ERRORS:
            raise ProtocolError("bad_json", "error reply shape")
        return m
    fields, check = REPLY_FIELDS[op]
    expected = fields | {"ev", "req", "session", "ok"}
    if op == "ac_status" and m.keys() == expected | {"send", "result", "state"}:
        if not _ok_legacy_ac_reply(m):
            raise ProtocolError("bad_json", "legacy status values")
        m = {k: v for k, v in m.items() if k in expected}
    if m.keys() != expected:
        raise ProtocolError("bad_json", "reply fields")
    if not check(m):
        raise ProtocolError("bad_json", "reply values")
    return m


def check_reply_matches(op: str, fields: dict[str, Any], reply: dict[str, Any]) -> None:
    """A write reply must echo what was written; otherwise the outcome is unknown, not success."""
    ok = True
    if op == "code_put":
        ok = reply["slot"] == fields["slot"] and reply["code"] == validate_code(fields["code"])
    elif op == "rule_put":
        ok = reply["rule"] == fields["rule"]
    elif op == "rule_del":
        ok = reply["id"] == fields["id"]
    elif op == "matcher_commit":
        ok = True  # slot/sha256 are compared by the hub against the matcher_begin it issued
    elif op == "matcher_frame":
        ok = reply["next"] == fields["offset"] + len(fields["data"]) // 2
    elif op == "experiment_start" or op == "experiment_stop":
        ok = True
    if not ok:
        raise ProtocolError("unknown_result", "reply does not echo the request")


def validate_event(m: dict[str, Any]) -> dict[str, Any]:
    """Host-side check of an unsolicited node line (ev=raw|rx|fire|error)."""
    ev = m.get("ev")
    keys = set(m)
    if ev == "raw":
        if keys != {"ev", "boot", "experiment", "seq", "start_ms", "end_ms", "timings", "overflow", "capture_loss"}:
            raise ProtocolError("bad_json", "raw fields")
        t = m["timings"]
        if not (_is_hex32(m["boot"]) and _is_hex32(m["experiment"]) and is_int(m["seq"], 1, U32)
                and is_int(m["start_ms"], 0, MAX_MS) and is_int(m["end_ms"], 0, MAX_MS)
                and m["end_ms"] >= m["start_ms"] and type(m["overflow"]) is bool
                and type(m["capture_loss"]) is bool and isinstance(t, list) and 1 <= len(t) <= MAX_TIMINGS
                and all(is_int(x, 1, U32) for x in t)):
            raise ProtocolError("bad_json", "raw values")
    elif ev == "rx":
        if keys != {"ev", "node", "start_ms", "end_ms", "seq", "repeat", "code"}:
            raise ProtocolError("bad_json", "rx fields")
        if not (m["node"] == "A" and is_int(m["start_ms"], 0, MAX_MS) and is_int(m["end_ms"], 0, MAX_MS)
                and m["end_ms"] >= m["start_ms"] and (m["seq"] is None or is_int(m["seq"], 1, U32))
                and type(m["repeat"]) is bool):
            raise ProtocolError("bad_json", "rx values")
        validate_code(m["code"])
    elif ev == "fire":
        base = {"ev", "rule", "action", "request_id", "stage"}
        if keys not in (base, base | {"error"}):
            raise ProtocolError("bad_json", "fire fields")
        if not (is_int(m["rule"], 0, 32) and m["action"] in ACTIONS and type(m["action"]) is int
                and _is_request_id(m["request_id"]) and m["stage"] in STAGES):
            raise ProtocolError("bad_json", "fire values")
        if "error" in m and m["error"] not in ERRORS:
            raise ProtocolError("bad_json", "fire error")
        if (m["stage"] in ("failed", "unknown")) != ("error" in m):
            raise ProtocolError("bad_json", "fire stage and error disagree")
    elif ev == "error":
        if keys != {"ev", "error"} or m["error"] not in ERRORS:
            raise ProtocolError("bad_json", "error event")
    else:
        raise ProtocolError("bad_json", "unknown event")
    return m


# --------------------------------------------------------------------------- LoRa payloads (type 0x10)
LORA_TYPE = 0x10
MSG_FIRE, MSG_RESULT = 0x03, 0x04
LORA_VERSION = 1
STATUS_OK, STATUS_BAD_REQUEST, STATUS_UNCONFIRMED, STATUS_BUSY, STATUS_UNAVAILABLE, STATUS_STORAGE = 1, 128, 129, 130, 131, 132
RESULT_STATUSES = (STATUS_OK, STATUS_BAD_REQUEST, STATUS_UNCONFIRMED, STATUS_BUSY, STATUS_UNAVAILABLE, STATUS_STORAGE)
FIRE_LEN, RESULT_LEN = 13, 15
FIRE_BUDGET_MS = 7000
BULB_BUDGET_MS = 2000


@dataclass(frozen=True)
class Fire:
    dest: int
    action: int
    rule: int
    request_id: int  # epoch(u32) << 32 | counter(u32)

    @property
    def epoch(self) -> int:
        return self.request_id >> 32

    @property
    def counter(self) -> int:
        return self.request_id & U32


@dataclass(frozen=True)
class Result:
    dest: int
    rule: int
    status: int
    request_id: int
    fire_seq: int


def make_request_id(epoch: int, counter: int) -> int:
    if not (is_int(epoch, 1, U32) and is_int(counter, 1, U32)):
        raise ValueError("epoch and counter must be nonzero u32")
    return (epoch << 32) | counter


def request_id_hex(rid: int) -> str:
    return f"{rid:016x}"


def encode_fire(f: Fire) -> bytes:
    if f.action not in ACTIONS or not is_int(f.dest, 1, 255) or not is_int(f.rule, 0, 32):
        raise ValueError("bad fire")
    make_request_id(f.epoch, f.counter)
    return bytes([MSG_FIRE, f.dest, f.action, f.rule, LORA_VERSION]) + f.request_id.to_bytes(8, "big")


def decode_fire(b: bytes) -> Fire:
    """Exact length, version, message and field checks. Anything else raises ValueError (no ACK, no action)."""
    if len(b) != FIRE_LEN or b[0] != MSG_FIRE or b[4] != LORA_VERSION:
        raise ValueError("bad FIRE framing")
    rid = int.from_bytes(b[5:13], "big")
    f = Fire(b[1], b[2], b[3], rid)
    if f.action not in ACTIONS or f.rule > 32 or f.dest == 0 or f.epoch == 0 or f.counter == 0:
        raise ValueError("bad FIRE fields")
    return f


def encode_result(r: Result) -> bytes:
    if (type(r.status) is not int or r.status not in RESULT_STATUSES or not is_int(r.fire_seq, 0, 0xFFFF)
            or not is_int(r.dest, 1, 255) or not is_int(r.rule, 0, 32)):
        raise ValueError("bad result")
    if not is_int(r.request_id, 1, 2**64 - 1) or not r.request_id >> 32 or not r.request_id & U32:
        raise ValueError("bad result")
    return bytes([MSG_RESULT, r.dest, r.rule, r.status, LORA_VERSION]) + r.request_id.to_bytes(8, "big") \
        + r.fire_seq.to_bytes(2, "big")


def decode_result(b: bytes) -> Result:
    """Unknown status values are rejected (fail closed): they never complete a transaction."""
    if len(b) != RESULT_LEN or b[0] != MSG_RESULT or b[4] != LORA_VERSION:
        raise ValueError("bad RESULT framing")
    r = Result(b[1], b[2], b[3], int.from_bytes(b[5:13], "big"), int.from_bytes(b[13:15], "big"))
    if r.status not in RESULT_STATUSES or r.rule > 32 or r.dest == 0 or not r.request_id >> 32 or not r.request_id & U32:
        raise ValueError("bad RESULT fields")
    return r


# --------------------------------------------------------------------------- LEGACY (pre-finale; do not use)
SOURCES = ("rf433", "ir")


@dataclass(frozen=True)
class Code:
    """LEGACY decoded-signal record from the RF/IR/servo prototype. Not used by the finale path."""

    src: str
    proto: str
    addr: str
    cmd: str

    @classmethod
    def from_msg(cls, m: dict[str, Any]) -> "Code":
        return cls(m["src"], m["proto"], str(m["addr"]), str(m["cmd"]))

    def to_dict(self) -> dict[str, str]:
        return asdict(self)

    def key(self) -> str:
        return f"{self.src}:{self.proto}:{self.addr}:{self.cmd}"


@dataclass
class Signal:
    """LEGACY taught-signal record. Not used by the finale path."""

    name: str
    kind: str
    code: Code
    taught_at: float
    aliases: list[str] = field(default_factory=list)

    def to_dict(self) -> dict[str, Any]:
        d = asdict(self)
        d["code"] = self.code.to_dict()
        return d

    @classmethod
    def from_dict(cls, d: dict[str, Any]) -> "Signal":
        return cls(d["name"], d["kind"], Code(**d["code"]), d["taught_at"], d.get("aliases", []))


def encode(msg: dict[str, Any]) -> bytes:
    """LEGACY line encoder (pre-finale tests only)."""
    return (json.dumps(msg, separators=(",", ":")) + "\n").encode()


def decode(line: bytes | str) -> dict[str, Any] | None:
    """LEGACY lenient decoder (pre-finale tests only). The finale path uses parse_request/validate_event."""
    line = line.decode(errors="replace") if isinstance(line, bytes) else line
    line = line.strip()
    if not line.startswith("{"):
        return None
    try:
        return json.loads(line)
    except json.JSONDecodeError:
        return None
