"""SIMULATED WiZ bulbs (in-process; no sockets). Models the state and the failure modes B must survive.

Only unicast getPilot/setPilot exist here: there is deliberately no broadcast and no toggle, and every
call is logged so tests can prove what B did. Real-UDP fake bulbs live in the bulbs builder's tests.
"""
from __future__ import annotations

from dataclasses import dataclass, field

DEFAULT_MACS = ("a8bb50000001", "a8bb50000002", "a8bb50000003")


@dataclass
class SimBulb:
    mac: str
    on: bool = False
    online: bool = True          # False: no reply at all (missing bulb / Wi-Fi gone)
    stuck: bool = False          # ignores setPilot but still answers getPilot with its real state
    stale: bool = False          # getPilot replays the state from before the last setPilot
    latency_ms: int = 25         # per transaction
    log: list[tuple[str, bool | None]] = field(default_factory=list)

    def set_pilot(self, on: bool) -> bool:
        """Unicast setPilot. Returns True if the bulb answered (the answer never proves its state)."""
        self.log.append(("setPilot", on))
        if not self.online:
            return False
        if not self.stuck:
            self.on = on
        return True

    def get_pilot(self) -> bool | None:
        """Fresh unicast getPilot: the real state, a stale replay, or None when silent."""
        self.log.append(("getPilot", None))
        if not self.online:
            return None
        return None if self.stale else self.on  # a replay cannot satisfy a fresh verification


class SimBulbNet:
    def __init__(self, macs: tuple[str, ...] = DEFAULT_MACS, extra_unlisted: int = 1) -> None:
        self.bulbs = {m: SimBulb(m) for m in macs}
        # Bulbs on the same network that B's allowlist does NOT include. They must never change.
        self.unlisted = {f"ffee0000000{i}": SimBulb(f"ffee0000000{i}") for i in range(extra_unlisted)}

    def all_on(self) -> bool:
        return all(b.on for b in self.bulbs.values())

    def all_off(self) -> bool:
        return not any(b.on for b in self.bulbs.values())

    def get(self, mac: str) -> SimBulb | None:
        return self.bulbs.get(mac) or self.unlisted.get(mac)


def run_bulb_transaction(net: SimBulbNet, allow: tuple[str, ...], on: bool, budget_ms: int) -> tuple[int, int]:
    """setPilot unicast to each allowlisted bulb, then a FRESH getPilot per bulb.

    Returns (status, elapsed_ms): 1 only if every listed bulb reports the expected state within the budget;
    131 for an empty allowlist (actions disabled); otherwise 129 (some bulb may have changed).
    """
    if not allow:
        return 131, 0
    elapsed = 0
    for mac in allow:
        b = net.get(mac)
        elapsed += b.latency_ms if b else 200
        if elapsed > budget_ms:
            return 129, budget_ms
        if b:
            b.set_pilot(on)
    ok = True
    for mac in allow:
        b = net.get(mac)
        elapsed += b.latency_ms if b else 200
        if elapsed > budget_ms:
            return 129, budget_ms
        state = b.get_pilot() if b else None
        ok = ok and state is on
    return (1 if ok else 129), elapsed
