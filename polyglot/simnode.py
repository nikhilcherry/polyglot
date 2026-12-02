"""SIMULATED Node A, Node B, the radio between them, and persistent node storage.

All results from this module are SIMULATED. Nothing here opens a port, a radio or a socket. The nodes keep
their own persistent state (`NodeStorage`, `NodeBState`); the server's copy of anything is irrelevant to
what they do. Timing assumptions (not measurements of hardware) are listed in the constants below.

Fidelity: Node A speaks the real USB protocol through `protocol.parse_request` and runs the real node-side
matcher/trigger code in `rules.py`. FIRE/RESULT use the real byte formats from `protocol.py`.
"""
from __future__ import annotations

import asyncio
import hashlib
import json
import os
import random
import secrets
import time
from collections import deque
from dataclasses import dataclass, field
from typing import Any, Awaitable, Callable

from . import protocol as P
from . import rules as R
from .simbulbs import DEFAULT_MACS, SimBulbNet, run_bulb_transaction
from .simremote import Frame

SIMULATED = "SIMULATED"

# ---- timing model (simulation assumptions, not hardware measurements)
FIRE_AIR_MS = 72            # 71.936 ms airtime at upstream modulation
ACK_MS = 40                 # ACK frame + turnaround
RETRY_MS = 600              # A retries an unACKed FIRE this often (TTL 2000 ms allows 3 attempts)
ATTEMPTS = 3
ACK_WINDOW_MS = 150         # B must finish the on-air ACK within this of first receipt
PERSIST_MS = 10             # B high-water persist + readback (limit 250 ms)
QUARANTINE_MS = 7000
A_NODE_ID, B_NODE_ID = 1, 2
EPOCH = 0x01020304
SNAPSHOT_MAX = 16 * 1024
DB_PUBLICATIONS = 512       # mirrored 16 KiB journal of 32-byte publication records
UPLOAD_IDLE_MS = 5000
CAPTURE_IDLE_MS = 50


# ======================================================================================= clock
class SimClock:
    """Monotonic milliseconds. Manual clocks make tests instant and deterministic."""

    def __init__(self, manual: bool = False, start_ms: int = 100_000) -> None:
        self.manual = manual
        self._t = start_ms
        self._base = time.monotonic()
        self._start = start_ms
        self._alarms: dict[object, tuple[int, Callable[[], None]]] = {}

    def now_ms(self) -> int:
        return self._t if self.manual else self._start + int((time.monotonic() - self._base) * 1000)

    def advance(self, ms: int) -> None:
        if not self.manual:
            raise RuntimeError("advance() is only for manual clocks")
        if ms < 0:
            raise ValueError("clock is monotonic")
        target = self._t + ms
        while self._alarms:
            key = min(self._alarms, key=lambda k: self._alarms[k][0])
            when, callback = self._alarms[key]
            if when > target:
                break
            del self._alarms[key]
            self._t = max(self._t, when)
            callback()
        self._t = target

    async def drive_until(self, done: asyncio.Future) -> None:
        """Drive scheduled hardware events in chronological order on the manual test clock."""
        if not self.manual:
            await done
            return
        while not done.done():
            if not self._alarms:
                raise RuntimeError("simulation has no scheduled completion")
            when = min(when for when, _ in self._alarms.values())
            self.advance(max(0, when - self.now_ms()))
            await asyncio.sleep(0)

    def alarm(self, deadline: int, callback: Callable[[], None]) -> Callable[[], None]:
        if self.manual:
            key = object()
            self._alarms[key] = deadline, callback
            return lambda: self._alarms.pop(key, None)
        loop = asyncio.get_running_loop()
        return loop.call_later(max(0, deadline - self.now_ms()) / 1000, callback).cancel

    async def sleep_ms(self, ms: int) -> None:
        if ms <= 0:
            await asyncio.sleep(0)
        elif self.manual:
            self.advance(ms)
            await asyncio.sleep(0)
        else:
            await asyncio.sleep(ms / 1000)

    async def sleep_until(self, t_ms: int) -> None:
        await self.sleep_ms(t_ms - self.now_ms())


# ======================================================================================= faults
FAULT_KINDS: dict[str, str] = {
    # USB transport (SimHub applies these to lines between node and host)
    "drop_request": "request never reaches the node (params: op)",
    "drop_reply": "node processes the request but its reply is lost (params: op)",
    "late_reply": "reply is delivered after delay_s seconds (params: op, delay_s)",
    "duplicate_reply": "reply is delivered twice (params: op)",
    "foreign_session_reply": "a reply with another session and the same req precedes the real one (params: op)",
    "drop_event": "next event of type ev is lost (params: ev)",
    "reorder_events": "the next two events are delivered in swapped order",
    "garble_event": "next event line is corrupted in transit (params: ev)",
    "disconnect_after": "link goes down after the node handles op; the reply is lost (params: op)",
    # Node A
    "capture_loss": "next capture overruns the queue: seq consumed, raw event not emitted, sticky loss latched",
    "truncate_capture": "next capture is reported with overflow=true",
    "store_full": "next changed write sees a full general journal; rule removals have a reserve",
    "store_error": "next snapshot commit fails with store_error; the old snapshot stays published",
    "store_interrupt": "next commit writes the bank but stops before publishing (power cut); store_error",
    # radio
    "fire_drop": "a FIRE transmission is lost on air",
    "ack_lost": "an ACK sent by B is lost on air (B still acts once)",
    "b_ack_fail": "B cannot complete its on-air ACK: reservation expires, no action",
    "result_drop": "RESULT lost on air (ALERT without ACK: no retry)",
    "result_delay": "RESULT delayed by delay_ms",
    "result_duplicate": "RESULT delivered twice",
    "stale_result": "an old request's RESULT (status 1) arrives before the real one",
    "result_wrong_seq": "RESULT echoes a different FIRE sequence",
    "b_store_fail": "B cannot persist its high-water mark (status 132, no action)",
}


class Faults:
    """Armed one-shot faults. Unknown kinds are an error so a typo can never silently pass a test."""

    def __init__(self) -> None:
        self._armed: list[dict[str, Any]] = []
        self.fired: list[tuple[str, dict[str, Any]]] = []

    def arm(self, kind: str, count: int = 1, **params: Any) -> None:
        if kind not in FAULT_KINDS:
            raise ValueError(f"unknown fault {kind!r}; known: {sorted(FAULT_KINDS)}")
        self._armed.append({"kind": kind, "count": count, "params": params})

    def take(self, kind: str, **ctx: Any) -> dict[str, Any] | None:
        for f in self._armed:
            if f["kind"] != kind:
                continue
            if any(k in ctx and ctx[k] != v for k, v in f["params"].items() if k in ("op", "ev")):
                continue
            f["count"] -= 1
            if f["count"] <= 0:
                self._armed.remove(f)
            self.fired.append((kind, dict(ctx)))
            return dict(f["params"])
        return None

    def pending(self) -> list[str]:
        return [f["kind"] for f in self._armed]

    def clear(self) -> None:
        self._armed.clear()


# ======================================================================================= storage
class MemBackend:
    """Named blobs with atomic replace. Tests can corrupt or remove entries to model media faults."""

    def __init__(self) -> None:
        self.files: dict[str, bytes] = {}

    def read(self, name: str) -> bytes | None:
        return self.files.get(name)

    def write(self, name: str, data: bytes) -> None:
        self.files[name] = bytes(data)


class DirBackend(MemBackend):
    """Same API on a directory (atomic via os.replace). Used for the simulated node's own files."""

    def __init__(self, path: str | os.PathLike[str]) -> None:
        self.path = os.fspath(path)
        os.makedirs(self.path, exist_ok=True)

    def read(self, name: str) -> bytes | None:
        try:
            with open(os.path.join(self.path, name), "rb") as f:
                return f.read()
        except FileNotFoundError:
            return None

    def write(self, name: str, data: bytes) -> None:
        tmp = os.path.join(self.path, name + ".tmp")
        with open(tmp, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, os.path.join(self.path, name))
        if os.name == "posix":
            directory = os.open(self.path, os.O_RDONLY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)


class StoreError(Exception):
    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


def _canon(o: Any) -> bytes:
    return json.dumps(o, sort_keys=True, separators=(",", ":")).encode()


def _checked_record(fields: dict[str, Any]) -> bytes:
    payload = {"version": 1, **fields}
    return _canon({**payload, "sha256_record": hashlib.sha256(_canon(payload)).hexdigest()})


def _read_record(data: bytes | None) -> dict[str, Any]:
    if data is None:
        raise ValueError("missing record")
    record = P.loads_strict(data)
    digest = record.pop("sha256_record")
    if digest != hashlib.sha256(_canon(record)).hexdigest() or record.get("version") != 1:
        raise ValueError("record integrity failure")
    return record


@dataclass
class Snapshot:
    codes: dict[int, dict[str, Any]] = field(default_factory=dict)
    matchers: dict[int, bytes] = field(default_factory=dict)
    rules: dict[int, list[int]] = field(default_factory=dict)

    def to_bytes(self) -> bytes:
        return _canon({"codes": {str(k): v for k, v in self.codes.items()},
                       "matchers": {str(k): v.hex() for k, v in self.matchers.items()},
                       "rules": {str(k): v for k, v in self.rules.items()}})

    @classmethod
    def from_bytes(cls, b: bytes) -> "Snapshot":
        o = json.loads(b)
        s = cls({int(k): P.validate_code(v) for k, v in o["codes"].items()},
                {int(k): bytes.fromhex(v) for k, v in o["matchers"].items()},
                {int(k): P.validate_rule(v) for k, v in o["rules"].items()})
        # every reference must resolve and every matcher must parse (all references checked before use)
        for k, m in s.matchers.items():
            if k not in P.MATCHER_SLOTS:
                raise ValueError("bad matcher slot")
            R.parse_matcher(m)
        for k in s.codes:
            if k not in P.CODE_SLOTS:
                raise ValueError("bad code slot")
        for rid, r in s.rules.items():
            if rid != r[1] or (r[2] not in s.codes and r[2] not in s.matchers):
                raise ValueError("dangling rule")
        return s

    def copy(self) -> "Snapshot":
        return Snapshot(dict(self.codes), dict(self.matchers), {k: list(v) for k, v in self.rules.items()})


class NodeStorage:
    """Two snapshot banks + a published-generation marker; never overwrites the only good copy.

    `marker` = {generation, bank, sha256, length}. On load only the exact published bank is trusted; if it
    fails verification the store is `corrupt` and execution stays disabled (an older bank is never resurrected).
    """

    def __init__(self, backend: MemBackend | None = None, provision: bool = True, faults: Faults | None = None) -> None:
        self.backend = backend or MemBackend()
        self.provision = provision
        self.faults = faults or Faults()
        self.state = "unprovisioned"
        self.generation = 0
        self.snap = Snapshot()
        self._bank = 0
        self.load()

    def load(self) -> None:
        self.snap = Snapshot()
        self.generation = 0
        raw = self.backend.read("marker")
        if raw is None:
            if self.provision and self.backend.read("bank0") is None and self.backend.read("bank1") is None:
                self.state = "ok"
                self.provision = False
                self._publish(Snapshot(), first=True)
            else:
                self.state = "unprovisioned"
            return
        try:
            mk = _read_record(raw)
            if not P.is_int(mk["generation"], 1) or not P.is_int(mk["bank"], 0, 1):
                raise ValueError("bad published generation")
            data = self.backend.read(f"bank{mk['bank']}")
            if data is None or len(data) != mk["length"] or hashlib.sha256(data).hexdigest() != mk["sha256"]:
                raise ValueError("bank does not match marker")
            self.snap = Snapshot.from_bytes(data)
            self.generation, self._bank, self.state = mk["generation"], mk["bank"], "ok"
        except Exception:
            self.snap, self.generation, self.state = Snapshot(), 0, "corrupt"

    @property
    def healthy(self) -> bool:
        return self.state == "ok"

    def _publish(self, snap: Snapshot, first: bool = False) -> None:
        data = snap.to_bytes()
        if len(data) > SNAPSHOT_MAX:
            raise StoreError("full")
        full = self.faults.take("store_full") is not None or self.generation >= DB_PUBLICATIONS
        if full:
            # Even an old, exhausted image may retire existing rules. Neither
            # a new rule nor any change to retained teaching can use this reserve.
            only_removes_rules = (
                snap.codes == self.snap.codes and snap.matchers == self.snap.matchers
                and len(snap.rules) < len(self.snap.rules)
                and all(self.snap.rules.get(key) == rule for key, rule in snap.rules.items())
            )
            if not only_removes_rules:
                raise StoreError("full")
        if self.faults.take("store_error") is not None:
            raise StoreError("store_error")
        bank = 0 if first else 1 - self._bank
        gen = self.generation + 1
        if gen > P.U32:
            raise StoreError("full")
        try:
            self.backend.write(f"bank{bank}", data)
            if self.backend.read(f"bank{bank}") != data:
                raise StoreError("store_error")
            if self.faults.take("store_interrupt") is not None:
                raise StoreError("store_error")
            marker = _checked_record({"generation": gen, "bank": bank, "length": len(data),
                                      "sha256": hashlib.sha256(data).hexdigest()})
            self.backend.write("marker", marker)
            self.load()
            if not self.healthy or self.generation != gen or self.snap.to_bytes() != data:
                raise StoreError("store_error")
        except OSError:
            self.state = "corrupt"
            raise StoreError("store_error") from None

    def commit(self, snap: Snapshot) -> None:
        if not self.healthy:
            raise StoreError("store_error")
        self._publish(snap)


class Allocator:
    """A's durable request-id source: reserves counter blocks of 64 while idle, skips unused values on boot."""

    BLOCK = 64

    def __init__(self, backend: MemBackend, epoch: int = EPOCH, provision: bool = True) -> None:
        self.backend, self.epoch = backend, epoch
        self.healthy = False
        self.counter = self.reserved = 0
        raw = backend.read("alloc")
        try:
            if raw is None:
                if not provision:
                    return
                hw = 0
            else:
                o = _read_record(raw)
                if o["epoch"] != epoch or not P.is_int(o["hw"], 0, P.U32):
                    return  # allocator identity lost or ambiguous: fail closed
                hw = o["hw"]
            self.counter, self.reserved = hw, hw
            self._reserve()
            self.healthy = True
        except Exception:
            self.healthy = False

    def _reserve(self) -> None:
        nxt = self.reserved + self.BLOCK
        if nxt > P.U32:
            raise StoreError("full")
        record = _checked_record({"epoch": self.epoch, "hw": nxt})
        self.backend.write("alloc", record)
        if self.backend.read("alloc") != record:
            raise StoreError("store_error")
        self.reserved = nxt

    def next(self) -> int:
        if not self.healthy:
            raise StoreError("unavailable")
        if self.counter + 1 > self.reserved:
            self._reserve()
        self.counter += 1
        return P.make_request_id(self.epoch, self.counter)


# ======================================================================================= Node B
@dataclass
class _Reservation:
    identity: tuple[bytes, int]
    received_ms: int
    state: str = "running"
    result: bytes | None = None


class NodeB:
    """Receives FIRE, ACKs first, persists a high-water mark, runs the bulb transaction, reports RESULT."""

    def __init__(self, clock: SimClock, faults: Faults, net: SimBulbNet, backend: MemBackend | None = None,
                 allow: tuple[str, ...] = DEFAULT_MACS, epoch: int = EPOCH, settled: bool = True, provision: bool = True) -> None:
        self.clock, self.faults, self.net, self.allow, self.epoch = clock, faults, net, allow, epoch
        self.backend = backend or MemBackend()
        self.wifi_up = True
        self.actions_run = 0
        self.log: list[str] = []
        self.timeline: list[tuple[int, str, int]] = []
        self._boot_generation = 0
        self.link_seq = 0
        if provision and self.backend.read("hw") is None:
            self.backend.write("hw", _checked_record({"epoch": epoch, "hw": 0}))
        self.boot(settled=settled)

    def boot(self, settled: bool = False) -> None:
        raw = self.backend.read("hw")
        self.hw = 0
        self.provisioned_ok = False
        try:
            record = _read_record(raw)
            if record["epoch"] == self.epoch and P.is_int(record["hw"]):
                self.hw = record["hw"]
                self.provisioned_ok = True
        except (KeyError, ValueError):
            pass
        self.seen: dict[int, _Reservation] = {}
        self.highest_seen = self.hw
        self._boot_generation += 1
        self.busy_until = 0
        self.boot_ms = self.clock.now_ms() - (QUARANTINE_MS if settled else 0)

    def reboot(self) -> None:
        self.boot(settled=False)

    @property
    def quarantined(self) -> bool:
        return self.clock.now_ms() < self.boot_ms + QUARANTINE_MS

    def _persist_hw(self, counter: int) -> bool:
        if self.faults.take("b_store_fail") is not None:
            return False
        record = _checked_record({"epoch": self.epoch, "hw": counter})
        try:
            self.backend.write("hw", record)
            if self.backend.read("hw") != record:
                raise OSError("readback mismatch")
        except OSError:
            self.provisioned_ok = False
            return False
        self.hw = counter
        return True

    def _result(self, f: P.Fire, status: int, fire_seq: int) -> bytes:
        return P.encode_result(P.Result(A_NODE_ID, f.rule, status, f.request_id, fire_seq))

    def on_fire(self, payload: bytes, sender: int, fire_seq: int,
                ack: Callable[[], None], result: Callable[[bytes], None]) -> None:
        """Receive a simulated on-air FIRE. ACK completion, verified save and bulb work are distinct events."""
        try:
            f = P.decode_fire(payload)
        except ValueError:
            return
        now = self.clock.now_ms()
        if (sender != A_NODE_ID or f.dest != B_NODE_ID or f.epoch != self.epoch or self.quarantined
                or not P.is_int(fire_seq, 0, 65535)):
            return
        self.seen = {k: v for k, v in self.seen.items() if now <= v.received_ms + P.FIRE_BUDGET_MS}
        identity = (bytes(payload), fire_seq)
        known = self.seen.get(f.request_id)
        generation = self._boot_generation

        def schedule(delay: int, callback: Callable[[], None]) -> None:
            def run() -> None:
                if self._boot_generation == generation:
                    callback()
            self.clock.alarm(self.clock.now_ms() + delay, run)

        if known is not None:
            if known.identity == identity and known.state != "expired":
                def repeat_ack() -> None:
                    ack()
                    if known.result is not None:
                        result(known.result)
                schedule(ACK_MS, repeat_ack)
            return
        if not (self.highest_seen < f.counter <= self.hw + 65536):
            return
        self.highest_seen = f.counter
        record = self.seen[f.request_id] = _Reservation(identity, now)

        def finish(status: int) -> None:
            record.state = "done"
            record.result = self._result(f, status, fire_seq)
            result(record.result)

        if not self.provisioned_ok:
            reject = P.STATUS_STORAGE
        elif not self.wifi_up or not self.allow:
            reject = P.STATUS_UNAVAILABLE
        elif now < self.busy_until:
            reject = P.STATUS_BUSY
        else:
            reject = None
        if reject is not None:
            def reject_after_ack() -> None:
                ack()
                finish(reject)
            schedule(ACK_MS, reject_after_ack)
            return
        self.busy_until = now + ACK_WINDOW_MS
        if self.faults.take("b_ack_fail") is not None:
            record.state = "expired"
            return

        def verified_save() -> None:
            if not self.wifi_up:
                self.busy_until = self.clock.now_ms()
                finish(P.STATUS_UNAVAILABLE)
                return
            if not self._persist_hw(f.counter):
                self.busy_until = self.clock.now_ms()
                finish(P.STATUS_STORAGE)
                return
            self.timeline.append((self.clock.now_ms(), "saved", f.request_id))
            self.timeline.append((self.clock.now_ms(), "bulbs", f.request_id))
            status, elapsed = run_bulb_transaction(self.net, self.allow, f.action == 240, P.BULB_BUDGET_MS)
            self.actions_run += 1
            self.busy_until = self.clock.now_ms() + elapsed
            schedule(elapsed, lambda: finish(status))

        def ack_complete() -> None:
            self.timeline.append((self.clock.now_ms(), "ack", f.request_id))
            ack()
            self.busy_until = self.clock.now_ms() + PERSIST_MS
            schedule(PERSIST_MS, verified_save)

        schedule(ACK_MS, ack_complete)


# ======================================================================================= Node A
class NodeErr(Exception):
    def __init__(self, code: str) -> None:
        super().__init__(code)
        self.code = code


@dataclass
class _Upload:
    id: str
    slot: int
    length: int
    sha: str
    data: bytearray
    last_ms: int


class SimNodeA:
    """USB-facing node. `handle_line` is the whole host interface; async events go out through `emit`."""

    def __init__(self, clock: SimClock, faults: Faults, storage: NodeStorage, allocator: Allocator,
                 node_b: NodeB | None, rng: random.Random, build: str = "two-node",
                 settled: bool = True, bulbs: tuple[SimBulbNet, tuple[str, ...]] | None = None) -> None:
        self.clock, self.faults, self.storage, self.alloc, self.b = clock, faults, storage, allocator, node_b
        self.rng, self.build = rng, build
        self.dest = 2 if build == "two-node" else 1
        self.local_bulbs = bulbs  # one-node backup: A drives the bulbs itself, no LoRa
        self.emit: Callable[[dict[str, Any]], None] = lambda ev: None
        self.spawn: Callable[[Awaitable[Any]], Any] = lambda c: asyncio.ensure_future(c)
        self.tasks: set[Any] = set()
        self.link_seq = 0
        self.last_rid: int | None = None
        self.injected_results: list[tuple[int, bytes]] = []  # (offset_ms after first TX, payload)
        self.ignored_results = 0
        self._receive_result: Callable[[int, bytes], None] | None = None
        self.boot(settled)

    # ---------------------------------------------------------------- lifecycle
    def boot(self, settled: bool = False) -> None:
        self.boot_id = secrets.token_hex(16)
        self._receive_result = None
        self.acquiring = False
        self.pending_decision: R.Decision | None = None
        self.cancel_alarm: Callable[[], None] | None = None
        self.boot_ms = self.clock.now_ms() - (QUARANTINE_MS if settled else 0)
        self.seq = 0
        self.session: str | None = None
        self.experiment: str | None = None
        self.capture_loss = False
        self.raw_output_paused = False
        self.raw_queue: deque[tuple[dict, dict | None]] = deque()
        self.loss_notice = False
        self.upload: _Upload | None = None
        self.ir_captures = 0
        self.ir_last_count = 0
        self.coolix_seen: str | None = None
        self.busy = False
        self.last_end_ms: int | None = None
        self.held_code: dict[str, Any] | None = None
        self.last_cap_end = -10**9
        self.fire_log: list[dict[str, Any]] = []
        self._reload_engine()

    def reboot(self) -> None:
        self._cancel_press()
        for t in list(self.tasks):
            t.cancel()  # nothing in flight survives a reboot and nothing is replayed
        self.tasks.clear()
        self.storage.load()
        self.alloc = Allocator(self.alloc.backend, self.alloc.epoch, provision=False)
        self.boot(settled=False)

    def _reload_engine(self) -> None:
        s = self.storage.snap
        tables = {k: R.parse_matcher(v) for k, v in s.matchers.items()}
        self.engine = R.TriggerEngine(dict(s.codes), tables, dict(s.rules))
        self.engine.last_end_ms = self.last_end_ms

    @property
    def quarantined(self) -> bool:
        return self.clock.now_ms() < self.boot_ms + QUARANTINE_MS

    @property
    def execution_enabled(self) -> bool:
        return self.storage.healthy and self.alloc.healthy

    # ---------------------------------------------------------------- USB
    def handle_line(self, line: bytes) -> list[dict[str, Any]]:
        try:
            m = P.parse_request(line)
        except P.ProtocolError as e:
            sess = None
            try:
                obj = P.loads_strict(line)
                s = obj.get("session")
                sess = s if isinstance(s, str) and P.HEX32.match(s) else None
            except P.ProtocolError:
                pass
            req = e.req or P.recover_req_from_line(line)
            if req and sess:
                return [self._err(req, sess, e.code)]
            return [{"ev": "error", "error": e.code}]
        req, op, sess = m["req"], m["op"], m["session"]
        try:
            if op == "hello":
                if self.session != sess:
                    self.upload = None  # an interrupted upload never survives a new session
                self.session = sess
                fields = {"version": 1, "node": "A", "boot": self.boot_id, "seq": self.seq, "simulated": True,
                          "build": self.build, "capture_idle_us": R.CAPTURE_IDLE_US, "capture_capable": True,
                          "generation": self.storage.generation, "store_state": self.storage.state,
                          "execution_enabled": self.execution_enabled}
            else:
                if sess != self.session:
                    raise NodeErr("bad_request")
                if self.experiment and op not in P.EXPERIMENT_OPS:
                    raise NodeErr("busy")
                self._expire_upload()
                fields = getattr(self, "_op_" + op)(m)
        except NodeErr as e:
            return [self._err(req, sess, e.code)]
        except StoreError as e:
            return [self._err(req, sess, e.code)]
        return [{"session": sess, "ev": "reply", "req": req, "ok": True, **fields}]

    @staticmethod
    def _err(req: int, sess: str, code: str) -> dict[str, Any]:
        return {"session": sess, "ev": "reply", "req": req, "ok": False, "error": code}

    def _fence(self) -> dict[str, Any]:
        self.drain_captures()
        now = self.clock.now_ms()
        return {"boot": self.boot_id, "seq": self.seq, "now_ms": now,
                "receiver_idle": not self.acquiring and now - self.last_cap_end >= CAPTURE_IDLE_MS, "capture_loss": self.capture_loss}

    def _expire_upload(self) -> None:
        if self.upload and self.clock.now_ms() - self.upload.last_ms > UPLOAD_IDLE_MS:
            self.upload = None

    def _commit(self, snap: Snapshot) -> None:
        self._cancel_press()
        self.storage.commit(snap)  # raises StoreError with the old generation intact
        self._reload_engine()

    def _referenced(self, slot: int) -> bool:
        return any(r[2] == slot for r in self.storage.snap.rules.values())

    # ---- ops
    def _op_list(self, m: dict[str, Any]) -> dict[str, Any]:
        s = self.storage.snap
        return {"codes": [{"slot": k, "code": s.codes[k]} for k in sorted(s.codes)],
                "matchers": [{"slot": k, "sha256": hashlib.sha256(s.matchers[k]).hexdigest()} for k in sorted(s.matchers)],
                "rules": [list(s.rules[k]) for k in sorted(s.rules)], "experiment": self.experiment,
                "generation": self.storage.generation, "store_state": self.storage.state,
                "execution_enabled": self.execution_enabled, **self._fence()}

    def _op_experiment_start(self, m: dict[str, Any]) -> dict[str, Any]:
        if self.experiment == m["experiment"]:
            return self._fence()  # idempotent; lets the host reconcile a lost start reply
        if self.experiment or self.upload or self.busy or self.acquiring:
            raise NodeErr("busy")
        self._cancel_press()
        self.experiment = m["experiment"]
        self.capture_loss = False
        return self._fence()

    def _op_experiment_stop(self, m: dict[str, Any]) -> dict[str, Any]:
        if self.experiment != m["experiment"]:
            raise NodeErr("bad_request")
        self.experiment = None  # every capture was emitted before this reply (same ordered stream)
        return self._fence()

    def _need_store(self) -> None:
        self.storage.load()
        if not self.storage.healthy:
            self._cancel_press()
            raise NodeErr("store_error")

    def _op_code_put(self, m: dict[str, Any]) -> dict[str, Any]:
        self._need_store()
        slot, code = m["slot"], P.validate_code(m["code"])
        s = self.storage.snap.copy()
        cur = s.codes.get(slot)
        if cur != code:
            if cur is not None and self._referenced(slot):
                raise NodeErr("in_use")
            if any(v == code for k, v in s.codes.items() if k != slot):
                raise NodeErr("in_use")
            s.codes[slot] = code
            self._commit(s)
        return {"slot": slot, "code": self.storage.snap.codes[slot]}

    def _op_matcher_begin(self, m: dict[str, Any]) -> dict[str, Any]:
        self._need_store()
        if self.upload or self.busy:
            raise NodeErr("busy")
        if m["slot"] in self.storage.snap.matchers and self._referenced(m["slot"]):
            raise NodeErr("in_use")
        up = _Upload(secrets.token_hex(16), m["slot"], m["length"], m["sha256"], bytearray(),
                     self.clock.now_ms())
        self.upload = up
        return {"upload": up.id}

    def _op_matcher_frame(self, m: dict[str, Any]) -> dict[str, Any]:
        up = self.upload
        if up is None or up.id != m["upload"]:
            raise NodeErr("bad_request")
        data = bytes.fromhex(m["data"])
        if m["offset"] != len(up.data):
            self.upload = None
            raise NodeErr("bad_offset")
        if len(up.data) + len(data) > up.length:
            self.upload = None
            raise NodeErr("bad_length")
        up.data += data
        up.last_ms = self.clock.now_ms()
        return {"next": len(up.data)}

    def _op_matcher_commit(self, m: dict[str, Any]) -> dict[str, Any]:
        up = self.upload
        if up is None or up.id != m["upload"]:
            raise NodeErr("bad_request")
        self.upload = None  # any failure below discards the staged data; the old matcher stays
        self._need_store()
        data = bytes(up.data)
        if len(data) != up.length:
            raise NodeErr("bad_length")
        if hashlib.sha256(data).hexdigest() != up.sha:
            raise NodeErr("bad_checksum")
        try:
            R.parse_matcher(data)
        except P.ProtocolError:
            raise NodeErr("bad_matcher") from None
        s = self.storage.snap.copy()
        if s.matchers.get(up.slot) != data:
            if up.slot in s.matchers and self._referenced(up.slot):
                raise NodeErr("in_use")
            s.matchers[up.slot] = data
            self._commit(s)
        back = self.storage.snap.matchers[up.slot]
        return {"slot": up.slot, "sha256": hashlib.sha256(back).hexdigest()}

    def _op_rule_put(self, m: dict[str, Any]) -> dict[str, Any]:
        self._need_store()
        try:
            rule = P.validate_rule(m["rule"], dest=self.dest)
        except P.ProtocolError as e:
            raise NodeErr(e.code) from None
        s = self.storage.snap.copy()
        if rule[2] not in s.codes and rule[2] not in s.matchers:
            raise NodeErr("missing_trigger")
        cur = s.rules.get(rule[1])
        if cur is not None and cur != rule:
            raise NodeErr("in_use")
        if cur is None:
            s.rules[rule[1]] = rule
            self._commit(s)
        return {"rule": list(self.storage.snap.rules[rule[1]])}

    def _op_rule_del(self, m: dict[str, Any]) -> dict[str, Any]:
        self._need_store()
        s = self.storage.snap.copy()
        if s.rules.pop(m["id"], None) is not None:
            self._commit(s)
        return {"id": m["id"]}

    def _op_rules_clear(self, m: dict[str, Any]) -> dict[str, Any]:
        self._need_store()
        s = self.storage.snap.copy()
        if s.rules:
            s.rules = {}
            self._commit(s)
        return {"rules": []}

    def _op_action_run(self, m: dict[str, Any]) -> dict[str, Any]:
        if not self.execution_enabled or self.quarantined:
            raise NodeErr("unavailable")
        if self.busy:
            raise NodeErr("busy")
        try:
            rid = self.alloc.next()
        except StoreError as e:
            raise NodeErr(e.code) from None
        self.busy = True
        self._start(self._transaction(0, m["action"], rid, manual=True))
        return {"request_id": P.request_id_hex(rid)}

    def _op_ac_status(self, m: dict[str, Any]) -> dict[str, Any]:
        return {"seen": self.coolix_seen, "captures": self.ir_captures, "last_count": self.ir_last_count}

    def _observe_ir(self, timings: list[int], unreliable: bool) -> None:
        """Apply the firmware's first-frame Coolix checks to an external IR capture."""
        self.ir_captures = (self.ir_captures + 1) & P.U32
        self.ir_last_count = min(len(timings), P.MAX_TIMINGS)
        if (unreliable or len(timings) < 99 or not 3700 <= timings[0] <= 5700
                or not 3400 <= timings[1] <= 5400 or not 250 <= timings[98] <= 950):
            return
        value = 0
        for start in (2, 34, 66):
            pair = 0
            for i in range(start, start + 32, 2):
                mark, space = timings[i], timings[i + 1]
                one = 1150 <= space <= 2150
                if not 250 <= mark <= 950 or not (one or 200 <= space <= 950):
                    return
                pair = (pair << 1) | one
            byte = pair >> 8
            if byte ^ (pair & 0xff) != 0xff:
                return
            value = (value << 8) | byte
        self.coolix_seen = f"0x{value:06X}"

    def _start(self, coro: Awaitable[Any]) -> None:
        t = self.spawn(coro)
        self.tasks.add(t)
        t.add_done_callback(self.tasks.discard)

    # ---------------------------------------------------------------- receiver
    def _cancel_press(self) -> None:
        if self.cancel_alarm:
            self.cancel_alarm()
        self.cancel_alarm = None
        self.pending_decision = None

    def begin_capture(self, start_ms: int) -> None:
        # The first edge suspends a pending decision even when the following frame is long.
        if self.pending_decision and start_ms - self.last_cap_end >= R.SILENCE_MS:
            self._settle_press()
        if self.cancel_alarm:
            self.cancel_alarm()
            self.cancel_alarm = None
        self.acquiring = True

    def drain_captures(self) -> None:
        """One writer drains complete captures before a fence. Loss has its own notification slot."""
        while self.raw_queue:
            raw, decoded = self.raw_queue.popleft()
            self.emit(raw)
            if decoded:
                self.emit(decoded)
        if self.loss_notice:
            self.emit({"ev": "error", "error": "capture_loss"})
            self.loss_notice = False

    def _lost_capture(self) -> None:
        self.capture_loss = self.loss_notice = True
        if not self.raw_output_paused:
            self.drain_captures()

    @staticmethod
    def _repeat_marker(timings: list[int]) -> bool:
        # capture_decode.cpp accepts a complete NEC/LG marker or a train of such markers.
        if len(timings) % 4 != 3:
            return False
        for offset in range(0, len(timings), 4):
            if offset and timings[offset - 1] < 5800:
                return False
            for actual, nominal in zip(timings[offset:offset + 3], (9000, 2250, 560)):
                if abs(actual - nominal) > nominal // 4 + 40:
                    return False
        return True

    def receive(self, frame: Frame, start_ms: int, repeat: bool = False) -> None:
        """One complete capture (receiver idle for 50 ms after it). Synchronous; actions run as tasks."""
        timings = list(frame.timings)
        overflow = len(timings) > P.MAX_TIMINGS
        self.acquiring = False
        if self.faults.take("truncate_capture") is not None:
            overflow = True
        dur = max(0, sum(timings) // 1000)
        end_ms = start_ms + dur
        decoded = None if overflow else frame.decoded
        if start_ms - self.last_cap_end >= R.SILENCE_MS:
            self.held_code = decoded
        elif (decoded is None and not overflow and self.held_code
              and self.held_code["proto"] in ("NEC", "LG") and self._repeat_marker(timings)):
            decoded, repeat = self.held_code, True
        elif self.held_code != decoded:
            self.held_code = None
        self.last_cap_end = end_ms
        if self.experiment:
            self.engine.last_end_ms = self.last_end_ms = end_ms
            if self.seq >= P.U32:
                self._lost_capture()
                return
            self.seq += 1
            seq = self.seq
            if self.faults.take("capture_loss") is not None or len(self.raw_queue) >= 4:
                self._lost_capture()
                return
            if overflow:
                self.capture_loss = self.loss_notice = True
            self._observe_ir(timings, self.capture_loss)
            raw = {"ev": "raw", "boot": self.boot_id, "experiment": self.experiment, "seq": seq,
                   "start_ms": start_ms, "end_ms": end_ms, "timings": timings[:P.MAX_TIMINGS],
                   "overflow": overflow, "capture_loss": self.capture_loss}
            rx = ({"ev": "rx", "node": "A", "start_ms": start_ms, "end_ms": end_ms, "seq": seq,
                   "repeat": repeat, "code": decoded} if decoded else None)
            self.raw_queue.append((raw, rx))
            if not self.raw_output_paused:
                self.drain_captures()
            return  # no automation during an experiment
        self._observe_ir(timings, overflow)
        if decoded:
            self.emit({"ev": "rx", "node": "A", "start_ms": start_ms, "end_ms": end_ms, "seq": None,
                       "repeat": repeat, "code": decoded})
        enabled = self.execution_enabled and not self.quarantined
        d = self.engine.observe(start_ms, end_ms, decoded, timings, overflow, enabled=enabled)
        self.last_end_ms = self.engine.last_end_ms
        if d.gated:
            previous = self.pending_decision
            if previous:
                self.pending_decision = self.engine.continue_press(previous, d)
        else:
            self.pending_decision = d if d.fired and not repeat else None
        if self.pending_decision:
            self.cancel_alarm = self.clock.alarm(end_ms + R.SILENCE_MS, self._settle_press)

    def _settle_press(self) -> None:
        d = self.pending_decision
        self._cancel_press()
        if not d or self.experiment or not self.execution_enabled or self.acquiring:
            return
        if self.busy:
            self.emit({"ev": "error", "error": "busy"})
            return
        try:
            rid = self.alloc.next()
        except StoreError as e:
            self.emit({"ev": "error", "error": e.code})
            return
        self.busy = True
        self.fire_log.append({"rule": d.rule, "action": d.action, "matched": d.matched, "slot": d.slot,
                              "temperature": d.temperature})
        self._start(self._transaction(d.rule, d.action, rid, manual=False))

    # ---------------------------------------------------------------- action transaction (A side)
    def _fire_ev(self, rule: int, action: int, rid: int, stage: str, error: str | None = None) -> None:
        ev: dict[str, Any] = {"ev": "fire", "rule": rule, "action": action, "request_id": P.request_id_hex(rid),
                              "stage": stage}
        if error:
            ev["error"] = error
        self.emit(ev)

    async def _transaction(self, rule: int, action: int, rid: int, manual: bool) -> None:
        boot = self.boot_id
        try:
            await self._transaction_inner(rule, action, rid, manual)
        finally:
            if self.boot_id == boot:
                self.busy = False

    async def _transaction_inner(self, rule: int, action: int, rid: int, manual: bool) -> None:
        clock = self.clock
        if not manual:
            self._fire_ev(rule, action, rid, "heard")
        if self.build == "one-node":
            net, allow = self.local_bulbs  # type: ignore[misc]
            status, el = run_bulb_transaction(net, allow, action == 240, P.BULB_BUDGET_MS)
            await clock.sleep_ms(el)
            self._finish(rule, action, rid, status)
            return
        assert self.b is not None
        t0 = clock.now_ms()
        deadline = t0 + P.FIRE_BUDGET_MS
        seq = self.link_seq = (self.link_seq + 1) & 0xFFFF
        payload = P.encode_fire(P.Fire(self.dest, action, rule, rid))
        boot = self.boot_id
        completion = asyncio.get_running_loop().create_future()
        acked = False

        def receive_result(sender: int, wire: bytes) -> None:
            try:
                r = P.decode_result(wire)
            except ValueError:
                self.ignored_results += 1
                return
            if (sender != B_NODE_ID or r.dest != A_NODE_ID or r.request_id != rid
                    or r.rule != rule or r.fire_seq != seq or clock.now_ms() >= deadline):
                self.ignored_results += 1
                return
            if not completion.done():
                completion.set_result(r.status)

        def deliver(wire: bytes) -> None:
            if self._receive_result:
                self._receive_result(B_NODE_ID, wire)

        def send_result(wire: bytes) -> None:
            for arrival, data in self._result_air(wire, clock.now_ms() + FIRE_AIR_MS):
                clock.alarm(arrival, lambda data=data: deliver(data))

        def receive_ack() -> None:
            nonlocal acked
            if self.faults.take("ack_lost") is not None:
                return
            if not acked and not completion.done() and self.boot_id == boot:
                acked = True
                self._fire_ev(rule, action, rid, "delivered")

        def transmit() -> None:
            if acked or completion.done() or self.boot_id != boot:
                return
            if self.faults.take("fire_drop") is not None:
                return
            clock.alarm(clock.now_ms() + FIRE_AIR_MS,
                        lambda: self.b.on_fire(payload, A_NODE_ID, seq, receive_ack, send_result))

        self._fire_ev(rule, action, rid, "sent")
        self._receive_result = receive_result
        for offset, wire in self.injected_results:
            clock.alarm(t0 + offset, lambda wire=wire: deliver(wire))
        self.injected_results.clear()
        alarms = [clock.alarm(t0 + i * RETRY_MS, transmit) for i in range(ATTEMPTS)]
        def expire() -> None:
            if not completion.done():
                completion.set_result(None)
        alarms.append(clock.alarm(deadline, expire))
        try:
            await clock.drive_until(completion)
            status = completion.result()
            self.last_rid = rid
            if status is None:
                self._fire_ev(rule, action, rid, "unknown", "unknown_result")
            else:
                self._finish(rule, action, rid, status)
        finally:
            for cancel in alarms:
                cancel()
            if self._receive_result is receive_result:
                self._receive_result = None

    def _result_air(self, res: bytes, at: int) -> list[tuple[int, bytes]]:
        out: list[tuple[int, bytes]] = []
        if self.faults.take("stale_result") is not None and self.last_rid is not None:
            old = P.Result(A_NODE_ID, 0, 1, self.last_rid, 0)
            out.append((at - 1, P.encode_result(old)))
        if self.faults.take("result_drop") is not None:
            return out
        if self.faults.take("result_wrong_seq") is not None:
            r = P.decode_result(res)
            res = P.encode_result(P.Result(r.dest, r.rule, r.status, r.request_id, (r.fire_seq + 1) & 0xFFFF))
        dl = self.faults.take("result_delay")
        at += int(dl.get("delay_ms", 0)) if dl else 0
        out.append((at, res))
        if self.faults.take("result_duplicate") is not None:
            out.append((at + 5, res))
        return out

    def _finish(self, rule: int, action: int, rid: int, status: int) -> None:
        self.last_rid = rid
        if status == P.STATUS_OK:
            self._fire_ev(rule, action, rid, "confirmed")
        elif status == P.STATUS_UNCONFIRMED:
            self._fire_ev(rule, action, rid, "unknown", "unknown_result")  # bulbs may have changed
        else:
            err = {P.STATUS_BAD_REQUEST: "bad_request", P.STATUS_BUSY: "busy",
                   P.STATUS_UNAVAILABLE: "unavailable", P.STATUS_STORAGE: "store_error"}[status]
            self._fire_ev(rule, action, rid, "failed", err)
