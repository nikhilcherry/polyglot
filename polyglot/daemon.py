"""Loopback-only finale daemon, ordered node consumer and durable public state."""

import argparse
import asyncio
import copy
import secrets
from contextlib import suppress
from pathlib import Path

from aiohttp import web

from .experiments import SILENCE, Experiments, utc
from .hub import HubError, SerialHub
from .protocol import validate_code
from .server_rules import ACTIONS, Rules, healthy, public_draft
from .server_store import ServerStore, StateError
from .simhub import SimHub


class Polyglot:
    def __init__(self, hub, data_dir: Path):
        self.hub = hub
        self.hub.on_event = self.on_event
        self.store = ServerStore(Path(data_dir), hub.simulated)
        self.experiments = Experiments(self)
        self.rules = Rules(self)
        self.mutation = asyncio.Lock()
        self.listeners = set()
        self.human_token = secrets.token_urlsafe(32)
        self.monitor = None
        self.connection = None
        self.last_rx_end = None
        self.learn_from_ms = 0
        self.experiments.invalidate("daemon_restart")
        learn = self.store.state["learning"]
        if learn and learn["status"] == "waiting":
            learn["status"] = "interrupted"
        self.save()

    def save(self, raw=None):
        self.store.save(raw)
        for listener in self.listeners:
            listener.set()

    def note(self, kind, **fields):
        events = self.store.state["activity"]
        events.append({"utc": utc(), "kind": kind, "source": self.hub.SOURCE, **fields})
        del events[:-300]

    async def ordered(self, op, *, reconcile_rules=False, **fields):
        reply = await self.hub.request(op, **fields)
        await self.hub.wait_consumed(reply.event_cursor, timeout=8)
        if op == "list" and (reconcile_rules or not healthy(reply)):
            self.rules.reconcile(reply)
        return reply

    async def connect(self):
        await self.hub.start()
        node = await self.ordered("list")
        new_session = self.connection != self.hub.connection_id
        if new_session:
            self.experiments.invalidate("reconnected")
            self.last_rx_end = None
        orphan = node["experiment"]
        exp = self.experiments.exp
        if orphan and (new_session or not exp or exp["status"] != "running" or exp["id"] != orphan):
            if not exp or exp["id"] != orphan:
                # Archive the formerly selected experiment; the orphan's missing prefix stays explicit.
                self.experiments.create_record(orphan, node["boot"], node["seq"], "orphan_experiment")
            self.save()
            await self.ordered("experiment_stop", experiment=orphan)
            self.experiments.exp["stopped"] = True
            node = await self.ordered("list")
        if healthy(node):
            self.rules.reconcile(node)
        self.connection = self.hub.connection_id

    async def start(self):
        try:
            await self.connect()
        except (HubError, OSError):
            self.note("error", error="disconnected")
            self.save()
        self.monitor = asyncio.create_task(self.monitor_node())

    async def close(self):
        if self.monitor:
            self.monitor.cancel()
            with suppress(asyncio.CancelledError):
                await self.monitor
        await self.hub.stop()
        self.experiments.invalidate("daemon_stopped")
        try:
            self.save()
        finally:
            self.store.close()

    async def monitor_node(self):
        last = asyncio.get_running_loop().time()
        while True:
            await asyncio.sleep(0.2)
            now = asyncio.get_running_loop().time()
            if now - last < 2 and not self.experiments.pending_attempt():
                continue
            async with self.mutation:
                try:
                    if not self.hub.connected or self.connection != self.hub.connection_id:
                        if self.experiments.invalidate("connection_lost"):
                            self.save()
                        if now - last >= 2:
                            await self.connect()
                    elif self.experiments.pending_attempt():
                        await self.experiments.close_attempt()
                        if now - last >= 2 and self.experiments.exp["status"] == "running":
                            await self.experiments.fence()
                    elif self.experiments.exp and self.experiments.exp["status"] == "running":
                        await self.experiments.fence()
                    elif self.store.state["reset"] == "unknown" or any(
                        d["status"] in {"saving", "deleting"} for d in self.store.state["drafts"].values()
                    ):
                        await self.rules.verify_after_write()
                except (HubError, StateError, OSError):
                    if self.store.failed:
                        return
            if now - last >= 2:
                last = now

    def learn_rx(self, event):
        start, end = event["start_ms"], event["end_ms"]
        prev, self.last_rx_end = self.last_rx_end, end
        l = self.store.state["learning"]
        if not l or l["status"] != "waiting" or event["repeat"] or start < self.learn_from_ms:
            return
        code = validate_code(event["code"])
        if prev is not None and start - prev < SILENCE:
            if l["captures"] and code != l["code"]:
                l["status"] = "ambiguous"
            return
        if l["captures"] == 0:
            l.update(code=code, captures=1)
        elif l["code"] != code:
            l["status"] = "different_codes"
        elif any(s["code"] == code for s in self.store.state["signals"].values()):
            l["status"] = "already_taught"
        else:
            l.update(status="learned", captures=2)
            self.store.state["signals"][l["name"]] = dict(l)

    async def on_event(self, event):
        kind = event["ev"]
        if kind == "raw":
            self.experiments.raw(event)
            return
        if kind == "error":
            self.experiments.invalidate(event["error"])
            l = self.store.state["learning"]
            if l and l["status"] == "waiting":
                l["status"] = "interrupted"
            self.note("error", error=event["error"])
        elif kind == "rx":
            if event["seq"] is None:
                self.learn_rx(event)
            self.note("rx", code=event["code"], repeat=event["repeat"])
        elif kind == "fire":
            self.note("fire", **{k: v for k, v in event.items() if k != "ev"})
        self.save()

    async def learn(self, name):
        node = await self.ordered("list")
        if node["experiment"] or name in ACTIONS or name in self.store.state["signals"]:
            raise StateError("name_unavailable_or_experiment_running")
        # A normal decoded diagnostic may be buffered while USB has no credit.
        # Only a press starting on the new side of this node-clock fence can count.
        self.learn_from_ms = node["now_ms"] + (0 if node["receiver_idle"] else 1)
        l = {"name": name, "status": "waiting", "captures": 0}
        self.store.state["learning"] = l
        self.save()
        return l

    def rule_snapshot(self):
        state = self.store.state
        drafts = [public_draft(d) for d in state["drafts"].values()]
        for d in drafts:
            if d["status"] == "active":
                if state["reset"] == "unknown":
                    d.update(status="unverified", outcome="unknown")
                elif not self.hub.connected or self.connection != self.hub.connection_id:
                    d.update(status="unverified", outcome="disconnected")
        rules = [
            {**d, "draft_id": d["id"], "id": d["rule_id"]}
            for d in drafts
            if "rule_id" in d and d["status"] != "deleted"
        ]
        drift = list(state["drift"])
        if state["reset"] == "unknown" and "reset_outcome_unknown" not in drift:
            drift.append("reset_outcome_unknown")
        return {"drafts": drafts, "rules": rules, "drift": drift}

    def public_signals(self):
        state = self.store.state
        signals = list(state["signals"].values())
        if state["learning"] and state["learning"]["status"] != "learned":
            signals = [*signals, state["learning"]]
        return signals

    def snapshot(self):
        if self.store.failed:
            raise StateError("store_error", 503)
        # Opening the serial port starts the handshake. Only a validated initial
        # inventory establishes the node identity and its capabilities.
        ready = self.hub.connected and self.hub.initial is not None
        return copy.deepcopy(
            {
                "simulated": self.hub.simulated,
                "source": self.hub.SOURCE,
                "connected": ready,
                "rule_storage": self.hub.rule_storage if ready else None,
                "build": self.hub.hello["build"] if ready else None,
                "signals": self.public_signals(),
                **self.rule_snapshot(),
                "experiment": self.experiments.public(),
                "activity": self.store.state["activity"],
            }
        )


def make_app(pg):
    from .server_api import make_app as build_app

    return build_app(pg)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1", choices=["127.0.0.1"])
    parser.add_argument("--port", type=int, default=8770)
    parser.add_argument("--data", type=Path, default=Path.home() / ".polyglot")
    parser.add_argument("--serial")
    args = parser.parse_args()
    hub = SerialHub(args.serial) if args.serial else SimHub(node_dir=args.data / "simulated-nodes")
    web.run_app(make_app(Polyglot(hub, args.data)), host=args.host, port=args.port, access_log=None)


if __name__ == "__main__":
    main()
