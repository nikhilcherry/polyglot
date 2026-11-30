"""Node-A reference logic in Python: matcher payload (PGM v1), integer framing, trigger/rule engine.

This is what Node A is specified to do (docs/CONTRACTS.md "Timing profiles and matcher payload" and
"Rule states"): compare a complete captured frame, with its parts, exactly against a table of rows.
It never solves patterns or calculates checksums. The simulator (`simnode.py`) runs this code as the
node, so the simulated node's behaviour comes from the node-side algorithm, not from the server.
It is a reference for tests and a second implementation to compare with the C++; it is not the C++.

The LEGACY block at the bottom is the pre-finale rule engine, kept only so un-rewritten modules import.
"""
from __future__ import annotations

import hashlib
import time
from dataclasses import dataclass, field
from typing import Any

from .protocol import ACTIONS, MATCHER_SLOTS, MAX_MATCHER_BYTES, MAX_TIMINGS, ProtocolError, U32

SILENCE_MS = 700
MAX_PARTS = 8
MAX_BITS = 512
MAX_ROWS = 16
MAX_ROW_BYTES = 64
CAPTURE_IDLE_US = 50_000
MAGIC = b"PGM"

Window = tuple[int, int]
RuleHit = tuple[int, int, int | None]  # rule id, slot, matching temperature (None for exact)


# --------------------------------------------------------------------------- matcher table
@dataclass(frozen=True)
class PartDesc:
    bits: int
    header: tuple[Window, Window] | None  # (mark window, space window)
    stop: bool


@dataclass(frozen=True)
class MatcherTable:
    mark: Window
    zero: Window
    one: Window
    gap: Window
    parts: tuple[PartDesc, ...]
    rows: tuple[tuple[int, bytes], ...]  # (temperature, packed bits), strictly ascending temperature

    @property
    def total_bits(self) -> int:
        return sum(p.bits for p in self.parts)

    def timing_count(self) -> int:
        """Number of raw durations one complete matching capture contains."""
        n = 0
        for i, p in enumerate(self.parts):
            n += 2 * p.bits + (2 if p.header else 0) + (1 if p.stop else 0) + (1 if i < len(self.parts) - 1 else 0)
        return n

    def lookup(self, bits: bytes) -> int | None:
        hits = [t for t, row in self.rows if row == bits]
        return hits[0] if len(hits) == 1 else None

    def classify(self, timings: list[int], overflow: bool = False) -> int | None:
        """Exact whole-frame lookup. None unless the capture decodes cleanly AND equals exactly one row."""
        parts = frame_timings(timings, overflow, self)
        if parts is None:
            return None
        return self.lookup(pack_bits(parts))


def pack_bits(parts: list[str]) -> bytes:
    s = "".join(parts)
    s += "0" * (-len(s) % 8)
    return bytes(int(s[i:i + 8], 2) for i in range(0, len(s), 8))


def _in(v: int, w: Window) -> bool:
    return w[0] <= v <= w[1]


def frame_timings(timings: list[int], overflow: bool, t: Any) -> list[str] | None:
    """Integer-only pulse-distance framing. `t` is a MatcherTable or any object with the same fields.

    Returns one bit string per part, or None (unsupported): overflow, any timing outside its window
    (including the rejection band between zero and one), wrong part length, or any surplus/missing timing.
    """
    if overflow or not timings or len(timings) > MAX_TIMINGS:
        return None
    n, i = len(timings), 0
    out: list[str] = []
    for pi, p in enumerate(t.parts):
        if p.header:
            if i + 2 > n or not _in(timings[i], p.header[0]) or not _in(timings[i + 1], p.header[1]):
                return None
            i += 2
        bits = []
        for _ in range(p.bits):
            if i + 2 > n or not _in(timings[i], t.mark):
                return None
            sp = timings[i + 1]
            if _in(sp, t.zero) and not _in(sp, t.one):
                bits.append("0")
            elif _in(sp, t.one) and not _in(sp, t.zero):
                bits.append("1")
            else:
                return None
            i += 2
        if p.stop:
            if i >= n or not _in(timings[i], t.mark):
                return None
            i += 1
        if pi < len(t.parts) - 1:
            if not p.stop or i >= n or not _in(timings[i], t.gap):
                return None
            i += 1
        out.append("".join(bits))
    return out if i == n else None


def _w(b: bytes, o: int) -> tuple[Window, int]:
    return (int.from_bytes(b[o:o + 4], "big"), int.from_bytes(b[o + 4:o + 8], "big")), o + 8


def parse_matcher(payload: bytes) -> MatcherTable:
    """Strictly validate and parse a PGM v1 payload. Raises ProtocolError('bad_matcher'|'bad_length')."""

    def bad(why: str) -> ProtocolError:
        return ProtocolError("bad_matcher", why)

    if not 1 <= len(payload) <= MAX_MATCHER_BYTES:
        raise ProtocolError("bad_length")
    if payload[:3] != MAGIC or len(payload) < 6:
        raise bad("magic")
    if payload[3] != 1:
        raise bad("version")
    nparts = payload[4]
    if not 1 <= nparts <= MAX_PARTS:
        raise bad("parts")
    o = 5
    if len(payload) < o + 32:
        raise bad("truncated")
    mark, o = _w(payload, o)
    zero, o = _w(payload, o)
    one, o = _w(payload, o)
    gap, o = _w(payload, o)
    for w in (mark, zero, one, gap):
        if not (0 < w[0] <= w[1] <= U32):
            raise bad("window")
    if not zero[1] < one[0]:
        raise bad("zero/one rejection band")
    if 8 * (one[0] - zero[1]) < sum(zero) or 2 * sum(one) < 3 * sum(zero):
        raise bad("ambiguous pulse-distance windows")
    if gap[1] >= CAPTURE_IDLE_US:
        raise bad("gap exceeds receiver idle limit")
    if not one[1] < gap[0]:
        raise bad("one window must end before gap")
    parts: list[PartDesc] = []
    total = 0
    for _ in range(nparts):
        if len(payload) < o + 19:
            raise bad("truncated")
        bits = int.from_bytes(payload[o:o + 2], "big")
        flags = payload[o + 2]
        o += 3
        hm, o = _w(payload, o)
        hs, o = _w(payload, o)
        if flags > 3 or bits == 0:
            raise bad("descriptor")
        has_header, stop = bool(flags & 1), bool(flags & 2)
        if has_header:
            if not (0 < hm[0] <= hm[1] and 0 < hs[0] <= hs[1]):
                raise bad("header window")
            header: tuple[Window, Window] | None = (hm, hs)
        else:
            if hm != (0, 0) or hs != (0, 0):
                raise bad("header bounds must be zero")
            header = None
        parts.append(PartDesc(bits, header, stop))
        total += bits
    if total > MAX_BITS:
        raise bad("too many bits")
    for p in parts[:-1]:
        if not p.stop:
            raise bad("non-final part needs a stop mark")
    if len(payload) < o + 1:
        raise bad("truncated")
    nrows = payload[o]
    o += 1
    if not 1 <= nrows <= MAX_ROWS:
        raise bad("rows")
    rb = (total + 7) // 8
    if rb > MAX_ROW_BYTES:
        raise bad("row too large")
    if len(payload) != o + nrows * (2 + rb):
        raise bad("length")
    rows: list[tuple[int, bytes]] = []
    prev: int | None = None
    seen: set[bytes] = set()
    pad = (-total) % 8
    for _ in range(nrows):
        temp = int.from_bytes(payload[o:o + 2], "big", signed=True)
        row = payload[o + 2:o + 2 + rb]
        o += 2 + rb
        if prev is not None and temp <= prev:
            raise bad("temperatures must be strictly ascending")
        if pad and row[-1] & ((1 << pad) - 1):
            raise bad("padding bits must be zero")
        if row in seen:
            raise bad("duplicate frame")
        seen.add(row)
        prev = temp
        rows.append((temp, row))
    table = MatcherTable(mark, zero, one, gap, tuple(parts), tuple(rows))
    if table.timing_count() > MAX_TIMINGS:
        raise bad("frame needs more than 1023 durations")
    return table


def encode_matcher(table_fields: dict[str, Any], rows: list[tuple[int, list[str]]]) -> bytes:
    """Build a PGM v1 payload from a profile dict (the make_profile shape) and (temperature, parts) rows.

    Test/simulator helper mirroring `polyglot.predict.build_matcher`'s byte format; rows are
    sorted by temperature. Raises ValueError on anything the node would refuse.
    """
    pf = table_fields
    out = bytearray(MAGIC + bytes([1, len(pf["parts"])]))
    for k in ("mark", "zero", "one", "gap"):
        out += pf[k][0].to_bytes(4, "big") + pf[k][1].to_bytes(4, "big")
    lens = []
    for p in pf["parts"]:
        h = p["header"]
        flags = (1 if h else 0) | (2 if p["stop"] else 0)
        out += p["bits"].to_bytes(2, "big") + bytes([flags])
        for w in (h or [[0, 0], [0, 0]]):
            out += w[0].to_bytes(4, "big") + w[1].to_bytes(4, "big")
        lens.append(p["bits"])
    rows = sorted(rows)
    out.append(len(rows))
    for temp, parts in rows:
        if [len(x) for x in parts] != lens or any(set(x) - {"0", "1"} for x in parts):
            raise ValueError("row shape does not match profile")
        out += temp.to_bytes(2, "big", signed=True) + pack_bits(parts)
    payload = bytes(out)
    try:
        parse_matcher(payload)
    except ProtocolError as e:
        raise ValueError(str(e)) from None
    return payload


def matcher_sha256(payload: bytes) -> str:
    return hashlib.sha256(payload).hexdigest()


# --------------------------------------------------------------------------- node trigger engine
@dataclass
class Decision:
    """What the node does about one observed signal."""

    fired: bool = False
    rule: int | None = None
    action: int | None = None
    dest: int | None = None
    slot: int | None = None
    temperature: int | None = None
    gated: bool = False           # ignored because the 700 ms silence gate was closed
    signature: tuple[RuleHit, ...] = ()
    matched: list[int] = field(default_factory=list)  # every enabled rule that matched (lowest fires)


class TriggerEngine:
    """Exact codes (slots 1-32) and temperature matchers (33-36) feeding six-byte rules.

    One press -> at most one action: the lowest matching rule ID fires once, after a 700 ms silence
    gate that EVERY observed signal (matched, ignored or unknown) extends.
    """

    def __init__(self, codes: dict[int, dict[str, Any]], matchers: dict[int, MatcherTable],
                 rules: dict[int, list[int]]) -> None:
        self.codes, self.matchers, self.rules = codes, matchers, rules
        self.last_end_ms: int | None = None

    def reset_gate(self) -> None:
        self.last_end_ms = None

    def observe(self, start_ms: int, end_ms: int, code: dict[str, Any] | None,
                timings: list[int] | None, overflow: bool = False, enabled: bool = True) -> Decision:
        gate_open = self.last_end_ms is None or (start_ms - self.last_end_ms) >= SILENCE_MS
        self.last_end_ms = end_ms if self.last_end_ms is None else max(self.last_end_ms, end_ms)
        if not enabled or overflow:
            return Decision(gated=not gate_open)
        hits: list[RuleHit] = []
        temperatures: dict[int, int | None] = {}
        for rid in sorted(self.rules):
            _, _, slot, _, _, active = self.rules[rid]
            if not active:
                continue
            if slot in self.codes and self.codes[slot] == code:
                hits.append((rid, slot, None))
            elif slot in self.matchers and slot in MATCHER_SLOTS and timings:
                if slot not in temperatures:
                    temperatures[slot] = self.matchers[slot].classify(timings)
                temp = temperatures[slot]
                if temp is not None:
                    hits.append((rid, slot, temp))
        if len({temp for temp in temperatures.values() if temp is not None}) > 1:
            hits = [hit for hit in hits if hit[2] is None]
        return self._decision(tuple(hits), gated=not gate_open)

    def continue_press(self, previous: Decision, current: Decision) -> Decision | None:
        if previous.signature == current.signature:
            return previous
        # The whole set of matching tables and their temperature must stay consistent.
        # An exact button has independent evidence on every frame of the same press.
        before = tuple(hit for hit in previous.signature if hit[2] is not None)
        after = tuple(hit for hit in current.signature if hit[2] is not None)
        surviving = tuple(hit for hit in previous.signature
                          if hit in current.signature and (hit[2] is None or before == after))
        return self._decision(surviving) if surviving else None

    def _decision(self, hits: tuple[RuleHit, ...], gated: bool = False) -> Decision:
        d = Decision(gated=gated, signature=hits, matched=[h[0] for h in hits])
        if hits and not gated:
            rid, slot, temp = hits[0]
            r = self.rules[rid]
            d.fired, d.rule, d.slot, d.temperature = True, rid, slot, temp
            d.dest, d.action = r[3], r[4]
            assert d.action in ACTIONS
        return d


# --------------------------------------------------------------------------- LEGACY (pre-finale; do not use)
from .protocol import Code  # noqa: E402  (legacy block only)

DEBOUNCE_S = 1.0


@dataclass
class CompiledRule:
    """LEGACY rule record from the RF/IR/servo prototype. Not used by the finale path."""

    id: int
    when: Code
    then: list[dict[str, Any]]

    def to_wire(self) -> dict[str, Any]:
        return {"op": "rule_put", "id": self.id, "when": self.when.to_dict(), "then": self.then}

    @classmethod
    def from_wire(cls, m: dict[str, Any]) -> "CompiledRule":
        return cls(int(m["id"]), Code(**m["when"]), list(m["then"]))


@dataclass
class RuleEngine:
    """LEGACY debounce engine. The finale path uses TriggerEngine."""

    rules: dict[int, CompiledRule] = field(default_factory=dict)
    _last: dict[str, float] = field(default_factory=dict)
    max_rules: int = 32

    def put(self, rule: CompiledRule) -> None:
        if rule.id not in self.rules and len(self.rules) >= self.max_rules:
            raise ValueError("rule table full")
        self.rules[rule.id] = rule

    def delete(self, rule_id: int) -> bool:
        return self.rules.pop(rule_id, None) is not None

    def match(self, code: Code, now: float | None = None) -> list[CompiledRule]:
        now = time.monotonic() if now is None else now
        k = code.key()
        if now - self._last.get(k, -1e9) < DEBOUNCE_S:
            return []
        self._last[k] = now
        return [r for r in self.rules.values() if r.when == code]
