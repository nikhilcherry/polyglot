"""Capture ordering, durable prediction commitments and human-attributed checks."""

import secrets
from datetime import UTC, datetime

from . import predict
from .hub import HubError
from .server_store import StateError
from .server_worker import run_worker

SILENCE = 700
OPEN = {"starting", "running"}


def utc():
    return datetime.now(UTC).isoformat(timespec="microseconds")


def alternate_shape(raw, profile):
    """Count parts against already frozen windows. Never fit windows on a check."""
    t = raw["timings"]
    if len(t) % 2 == 0 or raw["overflow"] or raw["capture_loss"]:
        raise ValueError("incomplete")
    intervals = []
    begin = 0
    for i in range(1, len(t), 2):
        if profile["gap"][0] <= t[i] <= profile["gap"][1]:
            intervals.append(t[begin:i])
            begin = i + 1
    intervals.append(t[begin:])
    expected = profile["parts"]
    if len(intervals) > 8:
        raise ValueError("too_many_parts")
    parts = []
    for i, interval in enumerate(intervals):
        template = expected[min(i, len(expected) - 1)]
        header = template["header"]
        if (
            header
            and len(interval) >= 2
            and all(lo <= t_us <= hi for (lo, hi), t_us in zip(header, interval[:2]))
        ):
            header_size = 2
        else:
            header_size = 0
            header = None
        bits = (len(interval) - header_size - 1) // 2
        parts.append({"bits": bits, "header": header, "stop": True})
    # A missing suffix can be a single truncated frame. The locked decoder
    # cannot tell if a shorter terminal part ended deliberately.
    lengths = [p["bits"] for p in parts]
    original = [p["bits"] for p in expected]
    if (
        len(parts) <= len(expected)
        and lengths[:-1] == original[: len(parts) - 1]
        and lengths[-1] <= original[len(parts) - 1]
    ):
        raise ValueError("partial_or_uncertain")
    return {**profile, "parts": parts}


class Experiments:
    def __init__(self, host):
        self.host = host
        self.store = host.store
        self.hub = host.hub

    @property
    def exp(self):
        return self.store.state["experiment"]

    def require(self, *status):
        if not self.exp or self.exp["status"] not in status:
            raise StateError("experiment_state")
        return self.exp

    def pending_attempt(self):
        if not self.exp or not self.exp["lock"]:
            return None
        attempts = self.exp["attempts"].get(self.exp["lock"]["lock_hash"], [])
        if attempts and attempts[-1]["status"] in {"arming", "armed", "closing"}:
            return attempts[-1]
        return None

    def invalidate(self, reason):
        e = self.exp
        if not e or e["status"] not in OPEN:
            return
        e.update(status="invalid", reason=reason)
        if e["request"]:
            e["request"]["status"] = "interrupted"
        a = self.pending_attempt()
        if a:
            a.update(status="finished", result="BAD CAPTURE", reason=reason)

    def create_record(self, experiment_id, boot, seq, reason=None):
        e = {
            "id": experiment_id,
            "status": "invalid" if reason else "starting",
            "boot": boot,
            "seq": seq,
            "first_seq": seq,
            "last_end": None,
            "request": None,
            "taught": [],
            "solution": None,
            "locks": [],
            "prepared": [],
            "lock": None,
            "attempts": {},
            "reason": reason,
            "stopped": False,
        }
        self.store.state["experiment"] = e
        return e

    async def start(self):
        if self.hub.experiment or (self.exp and self.exp["status"] in OPEN):
            raise StateError("experiment_busy")
        before = await self.host.ordered("list")
        if before["experiment"]:
            raise StateError("experiment_busy")
        e = self.create_record(secrets.token_hex(16), before["boot"], before["seq"])
        self.host.save()
        try:
            f = await self.host.ordered("experiment_start", experiment=e["id"])
            if (
                f["boot"] != e["boot"]
                or f["seq"] < e["first_seq"]
                or f["capture_loss"]
                or f["seq"] > e["seq"]
                or e["status"] == "invalid"
            ):
                raise StateError("start_fence")
            e.update(status="running", start_ms=f["now_ms"], fence_ms=f["now_ms"])
        except (HubError, StateError):
            self.invalidate("start_fence")
            self.host.save()
            raise
        self.host.save()
        return self.public()

    async def fence(self, stop=False):
        e = self.require("running", "invalid")
        preceding_seq = e["seq"]
        try:
            f = await (
                self.host.ordered("experiment_stop", experiment=e["id"])
                if stop
                else self.host.ordered("list")
            )
            if (
                f["boot"] != e["boot"]
                or f["seq"] > e["seq"]
                or f["seq"] < preceding_seq
                or (stop and f["seq"] != e["seq"])
                or f["now_ms"] < e.get("fence_ms", 0)
                or f["capture_loss"]
                or (not stop and f["experiment"] != e["id"])
            ):
                raise StateError("capture_loss")
        except (HubError, StateError):
            self.invalidate("capture_loss")
            self.host.save()
            raise
        e["fence_ms"] = f["now_ms"]
        return f

    def settled(self, f):
        prev = self.store.raw(self.exp["id"], f["seq"])
        return f["receiver_idle"] and (not prev or f["now_ms"] - prev["end_ms"] >= SILENCE)

    def check_free(self):
        if self.pending_attempt() or (
            self.exp["request"] and self.exp["request"]["status"] in {"arming", "waiting", "captured"}
        ):
            raise StateError("capture_pending")

    def training(self):
        e = self.exp
        return {
            row["temperature"]: [self.store.raw(e["id"], s) for s in row["seqs"]] for row in e["taught"]
        }

    async def request(self, t):
        e = self.require("running")
        self.check_free()
        if e["prepared"]:
            raise StateError("training_frozen")
        if any(row["temperature"] == t and row["complete"] for row in e["taught"]):
            raise StateError("temperature_complete")
        f = await self.fence()
        self.require("running")
        if not f["receiver_idle"]:
            raise StateError("release_remote")
        r = {
            "request_id": secrets.token_hex(16),
            "temperature": t,
            "seq": None,
            "status": "waiting",
            "after_seq": f["seq"],
            "after_ms": f["now_ms"],
        }
        e["request"] = r
        ahead = self.store.raw(e["id"], f["seq"] + 1)
        if ahead:
            self.assign_request(r, ahead)
        self.host.save()
        return r

    def assign_request(self, r, raw):
        if r["status"] != "waiting" or raw["seq"] != r["after_seq"] + 1:
            return
        prev = self.store.raw(self.exp["id"], raw["seq"] - 1)
        observed_since = prev["end_ms"] if prev else self.exp.get("start_ms", r["after_ms"])
        independent = raw["start_ms"] - observed_since >= SILENCE
        r.update(
            seq=raw["seq"],
            status="captured" if independent and raw["start_ms"] > r["after_ms"] else "ambiguous",
        )

    def continuation(self, raw, end_seq, profile, parts):
        """Track the whole press's release boundary even after its evidence conflicts."""
        last_end = raw["end_ms"]
        consistent = parts is not None
        for seq in range(raw["seq"] + 1, end_seq + 1):
            nxt = self.store.raw(self.exp["id"], seq)
            if nxt["start_ms"] - last_end >= SILENCE:
                break
            last_end = nxt["end_ms"]
            if consistent:
                try:
                    consistent = predict.frame(nxt, profile) == parts
                except ValueError:
                    consistent = False
        return last_end, consistent

    async def confirm(self, request_id, seq, temperature):
        e = self.require("running")
        r = e["request"]
        if not r or (r["request_id"], r["seq"], r["temperature"], r["status"]) != (
            request_id,
            seq,
            temperature,
            "captured",
        ):
            raise StateError("capture_request_mismatch")
        f = await self.fence()
        self.require("running")
        raw = self.store.raw(e["id"], seq)
        row = next((x for x in e["taught"] if x["temperature"] == temperature), None)
        pair = [self.store.raw(e["id"], s) for s in row["seqs"]] if row else []
        try:
            profile = predict.make_profile(pair + [raw])
            parts = predict.frame(raw, profile)
            if pair and predict.frame(pair[0], profile) != parts:
                raise ValueError("presses differ")
            last_end, consistent = self.continuation(raw, f["seq"], profile, parts)
            if not consistent:
                raise ValueError("ambiguous continuation")
        except ValueError:
            r["status"] = "ambiguous"
            self.host.save()
            raise StateError("presses_disagree_or_ambiguous") from None
        if not f["receiver_idle"] or f["now_ms"] - last_end < SILENCE:
            raise StateError("release_remote")
        if not row:
            row = {"temperature": temperature, "seqs": [], "complete": False}
            e["taught"].append(row)
            e["taught"].sort(key=lambda x: x["temperature"])
        row["seqs"].append(seq)
        row["complete"] = len(row["seqs"]) == 2
        r["status"] = "confirmed"
        e["solution"] = None
        self.host.save()
        return r

    async def solve(self, t):
        e = self.require("running")
        self.check_free()
        try:
            result = await run_worker("solve", self.training(), t)
        except (OSError, ValueError):
            result = {
                "status": "ABSTAIN",
                "reason": "Prediction worker unavailable.",
                "next_temperature": None,
            }
        self.require("running")
        e["solution"] = {**result, "temperature": t}
        self.host.save()
        return e["solution"]

    def scan(self, profile, parts, seq):
        for raw in self.store.prefix(self.exp["id"], seq):
            try:
                if predict.frame(raw, profile) == parts:
                    return "already_heard"
            except ValueError:
                return "unclassifiable_prefix"
        return None

    async def lock(self, t):
        e = self.require("running")
        result = await self.solve(t)
        if result["status"] != "PREDICTED":
            raise StateError("abstained")
        f = await self.fence()
        self.require("running")
        if not self.settled(f):
            raise StateError("release_remote")
        reason = self.scan(result["profile"], result["parts"], f["seq"])
        if reason:
            raise StateError(reason)
        training = self.training()
        record = {
            "experiment": e["id"],
            "boot": f["boot"],
            "seq": f["seq"],
            "temperature": t,
            "profile": result["profile"],
            "profile_hash": predict.digest(result["profile"]),
            "model_hash": result["model_hash"],
            "solver_version": predict.SOLVER_VERSION,
            "training_refs": {str(k): [r["seq"] for r in v] for k, v in training.items()},
            "training_hash": predict.digest({str(k): v for k, v in training.items()}),
            "parts": result["parts"],
            "bits": "".join(result["parts"]),
            "utc": utc(),
            "nonce": secrets.token_hex(16),
        }
        prepared_hash = predict.digest(record)
        e["prepared"].append({"prepared_hash": prepared_hash, "record": record})
        self.host.save()
        g = await self.fence()
        self.require("running")
        if f["seq"] != g["seq"] or g["now_ms"] < f["now_ms"] or not self.settled(g):
            raise StateError("lock_fence_changed")
        record = {**record, "prepared_hash": prepared_hash, "boundary_ms": g["now_ms"]}
        after = self.store.raw(e["id"], g["seq"] + 1)
        if after and after["start_ms"] <= g["now_ms"]:
            raise StateError("capture_crossed_lock")
        locked = {**record, "lock_hash": predict.digest(record)}
        e["locks"].append(locked)
        e["lock"] = locked
        e["attempts"][locked["lock_hash"]] = []
        self.host.save()
        return locked

    def verified_lock(self):
        e = self.exp
        lock = e["lock"]
        if not lock:
            raise StateError("lock_required")
        record = {k: v for k, v in lock.items() if k != "lock_hash"}
        training = {str(t): pair for t, pair in self.training().items()}
        preparation = next((p for p in e["prepared"] if p["prepared_hash"] == lock["prepared_hash"]), None)
        if (
            predict.digest(record) != lock["lock_hash"]
            or lock not in e["locks"]
            or not preparation
            or predict.digest(preparation["record"]) != lock["prepared_hash"]
            or predict.digest(training) != lock["training_hash"]
        ):
            self.invalidate("lock_digest_mismatch")
            e.update(status="invalid", reason="lock_digest_mismatch")
            self.host.save()
            raise StateError("lock_digest_mismatch")
        return lock

    async def arm(self, click=None):
        e = self.require("running")
        self.check_free()
        lock = self.verified_lock()
        if click and (e["id"], lock["lock_hash"]) != click[:2]:
            raise StateError("lock_changed")
        # Persist the click before requesting a wire fence. A racing frame counts.
        a = {
            "id": secrets.token_hex(16),
            "lock_hash": lock["lock_hash"],
            "utc": utc(),
            "status": "arming",
            "result": None,
            "seq": None,
            "actual": None,
            "click_seq": click[2] if click else e["seq"],
        }
        e["attempts"][lock["lock_hash"]].append(a)
        self.host.save()
        f = await self.fence()
        self.require("running")
        if not self.settled(f) or f["seq"] != a["click_seq"]:
            a.update(
                status="finished",
                result="BAD CAPTURE",
                reason="ambiguous_arming",
                seq=a["click_seq"] + 1 if f["seq"] > a["click_seq"] else None,
            )
        else:
            a.update(status="armed", after_seq=f["seq"], after_ms=f["now_ms"])
            raw = self.store.raw(e["id"], f["seq"] + 1)
            if raw:
                self.assign_attempt(a, raw)
        self.host.save()
        return a

    def assign_attempt(self, a, raw):
        if a["status"] == "armed" and raw["seq"] == a["after_seq"] + 1:
            a.update(status="closing", seq=raw["seq"])

    def raw(self, raw):
        e = self.exp
        if not e or (e["stopped"] and e["id"] != raw["experiment"]):
            e = self.create_record(raw["experiment"], raw["boot"], raw["seq"], "orphan_experiment")
        elif e["stopped"] and e["status"] == "stopped":
            e.update(status="invalid", reason="capture_after_stop_fence")
        if e["status"] in OPEN:
            if (
                raw["boot"] != e["boot"]
                or raw["experiment"] != e["id"]
                or raw["seq"] != e["seq"] + 1
                or (e["last_end"] is not None and raw["start_ms"] < e["last_end"])
            ):
                self.invalidate("sequence_or_boot_changed")
            elif any(
                raw["seq"] > lock["seq"] and raw["start_ms"] <= lock["boundary_ms"] for lock in e["locks"]
            ):
                self.invalidate("capture_crossed_lock")
            else:
                if e["request"]:
                    self.assign_request(e["request"], raw)
                a = self.pending_attempt()
                if a:
                    self.assign_attempt(a, raw)
                if raw["overflow"] or raw["capture_loss"]:
                    self.invalidate("capture_loss")
        e["seq"] = raw["seq"]
        e["last_end"] = raw["end_ms"]
        self.host.save(raw)

    async def close_attempt(self):
        a = self.pending_attempt()
        if not a or a["status"] != "closing":
            return
        f = await self.fence()
        if a["status"] == "closing" and self.finish_attempt(a, f):
            self.host.save()

    def finish_attempt(self, a, f):
        """Compare the owned frame once the ordered fence proves the press has ended."""
        lock = self.verified_lock()
        raw = self.store.raw(self.exp["id"], a["seq"])
        profile = lock["profile"]
        try:
            if raw["start_ms"] <= a["after_ms"]:
                raise ValueError("boundary")
            try:
                parts = predict.frame(raw, profile)
            except ValueError:
                # A complete different frame must be independently frameable. A
                # prefix of the expected shape may be a partial capture.
                candidate = alternate_shape(raw, profile)
                parts = predict.frame(raw, candidate)
                profile = candidate
        except ValueError:
            parts = None
        last_end, consistent = self.continuation(raw, f["seq"], profile, parts)
        if not f["receiver_idle"] or f["now_ms"] - last_end < SILENCE:
            return False
        if not consistent:
            result, reason = "BAD CAPTURE", "unclassifiable_or_ambiguous"
        elif self.scan(lock["profile"], parts, lock["seq"]) == "already_heard":
            result, reason = "INVALID: ALREADY HEARD", "actual_in_frozen_prefix"
        else:
            result = "MATCH" if parts == lock["parts"] else "MISMATCH"
            reason = "complete_frame_equal" if result == "MATCH" else "complete_frame_differs"
        a.update(status="finished", result=result, reason=reason, actual=parts)
        return True

    async def stop(self):
        e = self.require("running", "invalid")
        if self.hub.experiment == e["id"]:
            if e["status"] == "invalid":
                await self.host.ordered("experiment_stop", experiment=e["id"])
            else:
                f = await self.fence(stop=True)
                a = self.pending_attempt()
                if a and a["status"] == "closing":
                    if not self.finish_attempt(a, f):
                        a.update(status="finished", result="BAD CAPTURE", reason="stopped_before_release")
                elif a:
                    if a["status"] == "armed" and a["after_seq"] == f["seq"] and f["receiver_idle"]:
                        a.update(status="cancelled", reason="stopped_before_first_press")
                    else:
                        a.update(status="finished", result="BAD CAPTURE", reason="unverified_stop_boundary")
        elif e["status"] == "running":
            self.invalidate("stop_fence")
            self.host.save()
            raise StateError("stop_fence")
        e["stopped"] = True
        if e["status"] == "running":
            e["status"] = "stopped"
        if e["request"] and e["request"]["status"] in {"waiting", "captured"}:
            e["request"]["status"] = "interrupted"
        self.host.save()
        return self.public()

    def public(self, recorded=None):
        e = self.exp if recorded is None else recorded
        if not e:
            return None
        labels = {s: row["temperature"] for row in e["taught"] for s in row["seqs"]}
        heard = [
            {
                **{k: raw[k] for k in ("seq", "start_ms", "end_ms", "overflow", "capture_loss")},
                "temperature": labels.get(raw["seq"]),
            }
            for raw in self.store.prefix(e["id"], 2**32 - 1)
        ]
        return {
            k: e[k]
            for k in (
                "id",
                "status",
                "reason",
                "boot",
                "seq",
                "taught",
                "request",
                "solution",
                "lock",
                "locks",
                "attempts",
                "stopped",
            )
        } | {"heard": heard, "training_frozen": bool(e["prepared"])}
