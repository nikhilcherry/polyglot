"""Human approval and read-only reconciliation of node-owned rule storage."""

import hashlib
import secrets

from . import protocol
from .hub import HubError
from .predict import digest
from .server_store import StateError
from .server_worker import run_worker

ACTIONS = {"amma_light_on": 240, "amma_light_off": 241}


def public_draft(d):
    return {k: v for k, v in d.items() if k not in {"payload", "binding"}} | {
        k: v for k, v in d["binding"].items() if k not in {"code", "matcher"}
    }


def healthy(node):
    return node["store_state"] == "ok" and node["execution_enabled"]


class Rules:
    def __init__(self, host):
        self.host = host
        self.state = host.store.state

    def draft(self, id_):
        if id_ not in self.state["drafts"]:
            raise StateError("draft_not_found")
        return self.state["drafts"][id_]

    def checked_experiment(self):
        exp = self.host.experiments.require("running", "stopped")
        self.host.experiments.verified_lock()
        results = [a["result"] for attempts in exp["attempts"].values() for a in attempts]
        if "MATCH" not in results or any(
            x in {"MISMATCH", "INVALID: ALREADY HEARD", None} for x in results
        ):
            raise StateError("clean_prediction_check_required")
        return exp

    async def propose(self, data, source):
        if self.state["reset"] == "unknown":
            raise StateError("reset_pending_retry")
        action = data["action"]
        if action not in ACTIONS:
            raise StateError("bad_action", 400)
        b = {"source": source, "action": action}
        if "trigger" in data:
            name = data["trigger"]
            s = self.state["signals"].get(name)
            if not s:
                raise StateError("unknown_signal")
            b.update(
                trigger=name,
                code=s["code"],
                trigger_hash=digest(s["code"]),
                readback=f"When {name.replace('_', ' ')} is pressed, turn the light {action.split('_')[-1]}.",
            )
        else:
            exp = self.checked_experiment()
            training = self.host.experiments.training()
            lower, upper = min(training), max(training)
            limits = data["range"]
            lo, hi = (
                (lower, min(upper, limits["below"] - 1))
                if "below" in limits
                else (limits["min"], limits["max"])
            )
            if lo < lower or hi > upper or hi < lo or hi - lo >= 16:
                raise StateError("uncovered_range")
            try:
                payload = bytes.fromhex(await run_worker("matcher", training, lo, hi))
            except ValueError:
                raise StateError("uncovered_range") from None
            self.checked_experiment()
            text = f"{lo}–{hi}°C, using the AC settings you taught."
            if "below" in limits:
                text += f" Temperatures below {lower} aren't covered."
            b.update(
                range={"min": lo, "max": hi},
                settings="the AC settings you taught",
                rows=[
                    {"temperature": t, "source": "taught" if t in training else "predicted"}
                    for t in range(lo, hi + 1)
                ],
                experiment=exp["id"],
                matcher=payload.hex(),
                trigger_hash=hashlib.sha256(payload).hexdigest(),
                readback=f"Turn the light {action.split('_')[-1]} for {text}",
            )
        d = {
            "id": secrets.token_hex(16),
            "status": "pending",
            "outcome": None,
            "binding": b,
            "digest": digest(b),
        }
        self.state["drafts"][d["id"]] = d
        self.host.save()
        return public_draft(d)

    def reject(self, id_):
        d = self.draft(id_)
        if d["status"] != "pending":
            raise StateError("draft_state")
        d.update(status="rejected", outcome="human_rejected")
        self.host.save()
        return public_draft(d)

    @staticmethod
    def trigger_record(b, slot):
        if "code" in b:
            return "codes", {"slot": slot, "code": b["code"]}
        return "matchers", {"slot": slot, "sha256": b["trigger_hash"]}

    @classmethod
    def trigger_present(cls, node, b, slot):
        kind, record = cls.trigger_record(b, slot)
        return record in node[kind]

    def remember_trigger(self, b, slot):
        kind, record = self.trigger_record(b, slot)
        inventory = self.state["inventory"][kind]
        if record not in inventory:
            inventory.append(record)

    @classmethod
    def verified_trigger(cls, node, d):
        return (
            healthy(node)
            and d["digest"] == digest(d["binding"])
            and d["wire"][4] == ACTIONS.get(d["binding"]["action"])
            and d["wire"][1] == d["rule_id"]
            and cls.trigger_present(node, d["binding"], d["wire"][2])
        )

    @classmethod
    def saved(cls, node, d):
        return cls.verified_trigger(node, d) and d["wire"] in node["rules"]

    def reconcile(self, node):
        drift = []
        if node["store_state"] != "ok":
            drift.append("node_storage_unavailable")
        elif not node["execution_enabled"]:
            drift.append("node_execution_disabled")
        # A process can die after the node commits the trigger but before the
        # daemon records it. The durable approval identifies its exact slot and content.
        for d in self.state["drafts"].values():
            if d["status"] in {"saving", "active"} and self.verified_trigger(node, d):
                self.remember_trigger(d["binding"], d["wire"][2])
        original_inventory = self.state["inventory"]
        for kind in ("codes", "matchers"):
            for record in original_inventory[kind]:
                if record not in node[kind]:
                    drift.append(f"{kind}_slot_{record['slot']}_changed")
            for record in node[kind]:
                if record not in original_inventory[kind]:
                    drift.append(f"unexpected_{kind}_slot_{record['slot']}")
        clear_pending = self.state["reset"] == "unknown"
        if clear_pending and healthy(node):
            if not node["rules"]:
                self.state["drafts"].clear()
                self.state["reset"] = "confirmed"
            else:
                self.state["reset"] = "failed"
        known = []
        for d in self.state["drafts"].values():
            if d["status"] not in {"active", "saving", "deleting", "drift"}:
                continue
            wire = d["wire"]
            if not healthy(node):
                d.update(status="deleting" if d["status"] == "deleting" else "saving", outcome="unknown")
            elif d["status"] == "deleting" and all(r[1] != wire[1] for r in node["rules"]):
                d.update(status="deleted", outcome="confirmed")
            elif self.saved(node, d):
                d.update(status="active", outcome="confirmed")
                known.append(wire)
            else:
                drift.append(f"rule_{wire[1]}_different_or_missing")
                d.update(status="failed" if d["status"] == "saving" else "drift", outcome="disproved")
        for rule in node["rules"]:
            if rule not in known:
                drift.append(f"unknown_node_rule_{rule[1]}")
        if self.state["reset"] == "unknown":
            drift.append("reset_outcome_unknown")
        self.state["drift"] = drift
        self.host.save()

    async def verify_after_write(self):
        try:
            return await self.host.ordered("list", reconcile_rules=True)
        except HubError:
            return None

    async def approve(self, id_):
        d = self.draft(id_)
        b = d["binding"]
        if d["status"] != "pending" or digest(b) != d["digest"]:
            raise StateError("draft_state_or_digest")
        if self.host.hub.experiment:
            raise StateError("stop_experiment_first")
        if "matcher" in b:
            exp = self.checked_experiment()
            if not exp["stopped"] or exp["id"] != b["experiment"]:
                raise StateError("stop_experiment_first")
        elif self.state["signals"].get(b["trigger"], {}).get("code") != b["code"]:
            raise StateError("trigger_changed")
        node = await self.host.ordered("list", reconcile_rules=True)
        if self.state["drafts"].get(id_) is not d:
            raise StateError("draft_state")
        if not healthy(node) or self.state["reset"] == "unknown":
            raise StateError("node_storage_unavailable", 503)
        if node["experiment"]:
            raise StateError("stop_experiment_first")
        codes = "code" in b
        span = protocol.CODE_SLOTS if codes else protocol.MATCHER_SLOTS
        taken = {r["slot"] for r in node["codes" if codes else "matchers"]}
        slot = next((i for i in span if self.trigger_present(node, b, i)), None)
        if slot is None:
            slot = next((i for i in span if i not in taken), None)
        occupied = {r[1] for r in node["rules"]}
        rule_id = next((i for i in protocol.RULE_IDS if i not in occupied), None)
        if not slot or not rule_id:
            raise StateError("full")
        dest = 1 if self.host.hub.hello["build"] == "one-node" else 2
        wire = [1, rule_id, slot, dest, ACTIONS[b["action"]], 1]
        d.update(status="saving", outcome="unknown", rule_id=rule_id, wire=wire)
        self.host.save()
        try:
            if not self.trigger_present(node, b, slot):
                if codes:
                    await self.host.hub.request("code_put", slot=slot, code=b["code"])
                else:
                    await self.host.hub.upload_matcher(slot, bytes.fromhex(b["matcher"]))
                node = await self.host.ordered("list")
            if (
                not healthy(node)
                or not self.trigger_present(node, b, slot)
                or any(r[1] == rule_id and r != wire for r in node["rules"])
                or digest(b) != d["digest"]
            ):
                raise StateError("readback_conflict")
            self.remember_trigger(b, slot)
            self.host.save()
            await self.host.hub.request("rule_put", rule=wire)
        except (HubError, StateError):
            # A later FIFO list settles a lost reply. No automatic write replay.
            await self.verify_after_write()
            if d["status"] == "active":
                return public_draft(d)
            raise
        await self.verify_after_write()
        if d["status"] != "active":
            raise StateError(
                "unknown_result" if d["status"] == "saving" else "readback_conflict",
                503 if d["status"] == "saving" else 409,
            )
        return public_draft(d)

    async def delete(self, rule_id):
        node = await self.host.ordered("list", reconcile_rules=True)
        d = next(
            (
                d
                for d in self.state["drafts"].values()
                if d.get("rule_id") == rule_id and d["status"] == "active"
            ),
            None,
        )
        if not d or not self.saved(node, d):
            raise StateError("rule_not_verified")
        d.update(status="deleting", outcome="unknown")
        self.host.save()
        try:
            await self.host.hub.request("rule_del", id=rule_id)
        except HubError:
            await self.verify_after_write()
            if d["status"] != "deleted":
                raise
        else:
            await self.verify_after_write()
        if d["status"] != "deleted":
            raise StateError("unknown_result", 503)
        return public_draft(d)

    async def reset(self):
        node = await self.host.ordered("list", reconcile_rules=True)
        if node["experiment"] or not healthy(node):
            raise StateError("node_busy_or_unavailable")
        self.state["reset"] = "unknown"
        self.host.save()
        try:
            await self.host.hub.request("rules_clear")
        except HubError:
            await self.verify_after_write()
            if self.state["reset"] != "confirmed":
                raise
        else:
            await self.verify_after_write()
        if self.state["reset"] != "confirmed":
            raise StateError("unknown_result", 503)
        return "confirmed"
