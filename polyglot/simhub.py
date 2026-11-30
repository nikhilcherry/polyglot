"""SimHub: the simulated Node A (+ Node B, bulbs and remotes) behind the same `Hub` API as SerialHub.

Everything it reports is SIMULATED (`hub.simulated is True`, `hub.SOURCE == "SIMULATED"`, and `hello.simulated`).
The node keeps its own persistent state and keeps running when the server disconnects (`stop()`), exactly
what a node on a USB cable would do. Lines go through the real strict codec in both directions.

Simulator-only entry points (never exposed to AI or MCP): `press(button)`, `press_temperature(temp, ...)`,
`change_temperature(temp, covered)`. They take typed arguments, never codes or raw timings.
"""
from __future__ import annotations

import asyncio
import os
import random
import secrets
from typing import Any

from . import protocol as P
from .hub import Hub
from .simbulbs import DEFAULT_MACS, SimBulbNet
from .simnode import (CAPTURE_IDLE_MS, Allocator, DirBackend, Faults, MemBackend, NodeB, NodeStorage, SimClock,
                      SimNodeA, _checked_record, _read_record)
from .simremote import Frame, SimAC, SimCallButton, noise_frame

# Typed simulated presses (label shown on the page; never a code).
BUTTONS: dict[str, str] = {
    "call_button": "Call button (SIMULATED)",
    "ac_power_off": "AC remote · power off (SIMULATED)",
    "ac_mode": "AC remote · mode change (SIMULATED)",
    "ac_fan": "AC remote · fan change (SIMULATED)",
    "unknown_remote": "Another remote, unrecognised (SIMULATED)",
}


class SimHub(Hub):
    simulated = True
    SOURCE = "SIMULATED"

    def __init__(self, *, clock: SimClock | None = None, seed: int = 0, build: str = "two-node",
                 node_dir: str | os.PathLike[str] | None = None, ac: SimAC | None = None,
                 bulb_macs: tuple[str, ...] = DEFAULT_MACS, allow: tuple[str, ...] | None = None,
                 provision: bool = True, settled: bool | None = None, **hub_kw: Any) -> None:
        super().__init__(**hub_kw)
        self.clock = clock or SimClock()
        self.faults = Faults()
        self.rng = random.Random(seed)
        self.ac = ac or SimAC(seed=seed + 1)
        self.call_button = SimCallButton()
        self.net = SimBulbNet(bulb_macs)
        if build not in ("one-node", "two-node"):
            raise ValueError("unknown simulated build")
        self._press_lock = asyncio.Lock()
        self._capture_done = asyncio.Event()
        self._capture_done.set()
        epoch = secrets.randbelow(P.U32) + 1
        first_install = True
        if node_dir is not None:
            root = DirBackend(node_dir)
            first_install = provision and not os.listdir(node_dir)
            if first_install:
                root.write("installation", _checked_record({"epoch": epoch}))
            try:
                epoch = _read_record(root.read("installation"))["epoch"]
                if not P.is_int(epoch, 1):
                    raise ValueError("invalid installation epoch")
            except (ValueError, KeyError):
                epoch = 0  # refuse the link after loss of installation identity
            provision = first_install
        if settled is None:
            # A fresh demo represents an already powered room. Reopening persistent nodes
            # is a reboot and always starts the seven-second quarantine by default.
            settled = first_install
        a_back = DirBackend(os.path.join(node_dir, "node_a")) if node_dir else MemBackend()
        b_back = DirBackend(os.path.join(node_dir, "node_b")) if node_dir else MemBackend()
        self.storage = NodeStorage(a_back, provision=provision, faults=self.faults)
        alloc = Allocator(a_back, epoch=epoch, provision=provision)
        self.node_b: NodeB | None = None
        if build == "two-node":
            self.node_b = NodeB(self.clock, self.faults, self.net, b_back, allow=bulb_macs if allow is None else allow,
                                settled=settled, epoch=epoch, provision=provision)
        self.node = SimNodeA(self.clock, self.faults, self.storage, alloc, self.node_b, self.rng, build=build,
                             settled=settled, bulbs=(self.net, bulb_macs if allow is None else allow))
        self.node.emit = self._from_node
        self.node.spawn = lambda c: asyncio.get_running_loop().create_task(c)
        self._link_up = False
        self._held: dict[str, Any] | None = None
        self._cur_op: str | None = None
        self.sent_lines: list[bytes] = []  # every line the host wrote (tests assert nothing else leaves)

    # ------------------------------------------------------------------ transport
    async def _open(self) -> None:
        self._link_up = True

    async def _close(self) -> None:
        self._link_up = False
        self._held = None

    async def _write(self, line: bytes) -> None:
        if not self._link_up:
            raise OSError("simulated link is down")
        self.sent_lines.append(line)
        try:
            op = P.loads_strict(line).get("op")
        except P.ProtocolError:
            op = None
        if self.faults.take("drop_request", op=op) is not None:
            return
        if op == "experiment_stop":
            await self._capture_done.wait()
        self._cur_op = op
        outs = self.node.handle_line(line.rstrip(b"\n"))
        if self.faults.take("disconnect_after", op=op) is not None:
            self._link_up = False
            self._loop.call_soon(self._transport_lost, "disconnected")  # type: ignore[union-attr]
            return
        for o in outs:
            self._from_node(o)
        self._cur_op = None

    def _push(self, obj: dict[str, Any]) -> None:
        self._ingest((P.dumps(obj) + "\n").encode())

    def _from_node(self, obj: dict[str, Any]) -> None:
        """Everything the node emits. With no server attached the line is simply lost; the node carries on."""
        if not self._link_up:
            return
        if obj.get("ev") == "reply":
            op = self._cur_op
            if self.faults.take("drop_reply", op=op) is not None:
                return
            if (f := self.faults.take("late_reply", op=op)) is not None:
                self._loop.call_later(float(f.get("delay_s", 0.1)), self._push_if_up, obj)  # type: ignore[union-attr]
                return
            if self.faults.take("foreign_session_reply", op=op) is not None:
                self._push({**obj, "session": "f" * 32})
            self._push(obj)
            if self.faults.take("duplicate_reply", op=op) is not None:
                self._push(obj)
            return
        ev = obj.get("ev")
        if self.faults.take("drop_event", ev=ev) is not None:
            return
        if self.faults.take("garble_event", ev=ev) is not None:
            self._ingest(b'{"ev":"' + str(ev).encode() + b'","seq":\n')
            return
        if self._held is not None:
            held, self._held = self._held, None
            self._push(obj)
            self._push(held)
            return
        if self.faults.take("reorder_events") is not None:
            self._held = obj
            return
        self._push(obj)

    def _push_if_up(self, obj: dict[str, Any]) -> None:
        if self._link_up:
            self._push(obj)

    def flush_held(self) -> None:
        """Deliver an event held by `reorder_events` when no second event is coming."""
        if self._held is not None and self._link_up:
            h, self._held = self._held, None
            self._push(h)

    # ------------------------------------------------------------------ the room
    async def _hear(self, frames: list[tuple[Frame, int]], repeat: bool = False) -> None:
        """Deliver frames to the receiver. A gap shorter than the receiver's idle window merges frames into
        ONE capture (what a real receiver does); otherwise each frame is its own capture."""
        async with self._press_lock:
            merged: Frame | None = None
            for fr, gap_ms in frames:
                if merged is not None and gap_ms < CAPTURE_IDLE_MS:
                    merged = Frame(merged.timings + [gap_ms * 1000] + fr.timings, None, "merged")
                else:
                    if merged is not None:
                        await self._capture(merged, repeat)
                        await self.clock.sleep_ms(gap_ms - CAPTURE_IDLE_MS)
                    merged = fr
            if merged is not None:
                await self._capture(merged, repeat)

    async def _capture(self, fr: Frame, repeat: bool) -> None:
        start, boot = self.clock.now_ms(), self.node.boot_id
        self._capture_done.clear()
        self.node.begin_capture(start)
        try:
            await self.clock.sleep_ms(sum(fr.timings) // 1000 + CAPTURE_IDLE_MS)
            if self.node.boot_id == boot:
                self.node.receive(fr, start, repeat)
        finally:
            if self.node.boot_id == boot and self.node.acquiring:
                self.node.acquiring = False
                self.node._cancel_press()
                if self.node.experiment:
                    self.node.capture_loss = True
                    self.node.emit({"ev": "error", "error": "capture_loss"})
            self._capture_done.set()

    @staticmethod
    def _validate_repeats(repeats: int, gap_ms: int) -> None:
        if not P.is_int(repeats, 0, 100) or not P.is_int(gap_ms, CAPTURE_IDLE_MS, 60000):
            raise ValueError("invalid repeat count or gap")

    async def press(self, button: str, *, repeats: int = 0, repeat_gap_ms: int = 60) -> dict[str, Any]:
        """SIMULATED typed press of a named control. `repeats` extra auto-repeat frames of a held button."""
        self._validate_repeats(repeats, repeat_gap_ms)
        if not isinstance(button, str) or button not in BUTTONS:
            raise ValueError(f"unknown simulated control {button!r}")
        if button == "call_button":
            fr = self.call_button.frame()
        elif button == "ac_power_off":
            fr = self.ac.frame(power=False)
        elif button == "ac_mode":
            fr = self.ac.frame(mode="dry")
        elif button == "ac_fan":
            fr = self.ac.frame(fan=3)
        else:
            fr = noise_frame(self.rng)
        await self._hear([(fr, 0)])
        for _ in range(repeats):
            await self.clock.sleep_ms(repeat_gap_ms - CAPTURE_IDLE_MS)
            if button == "call_button":
                fr = self.call_button.frame()
            await self._hear([(fr, 0)], True)
        return {"simulated": True, "source": "SIMULATED", "button": button}

    async def press_temperature(self, temp: int, *, mode: str | None = None, fan: int | None = None,
                                power: bool | None = None, repeats: int = 0, repeat_gap_ms: int = 60,
                                truncated: bool = False, capture_loss: bool = False,
                                overlap_with_next: bool = False) -> dict[str, Any]:
        """SIMULATED: the remote already shows `temp` (set while covered) and is pointed at the receiver and pressed.

        Supported faults: truncated (receiver overflow), capture_loss (queue overrun), mode/fan/power changes,
        repeats (held button), overlap_with_next (a second remote's burst lands inside this capture).
        """
        self._validate_repeats(repeats, repeat_gap_ms)
        self.ac.bits(temp, mode, fan, power)
        self.ac.temp = temp
        if mode is not None:
            self.ac.mode = mode
        if fan is not None:
            self.ac.fan = fan
        if power is not None:
            self.ac.power = power
        if truncated:
            self.faults.arm("truncate_capture")
        if capture_loss:
            self.faults.arm("capture_loss")
        frames = [(self.ac.frame(temp), 0)]
        if overlap_with_next:
            frames.append((noise_frame(self.rng), 10))
        await self._hear(frames)
        for _ in range(repeats):
            await self.clock.sleep_ms(repeat_gap_ms - CAPTURE_IDLE_MS)
            await self._hear([(self.ac.frame(temp), 0)], True)
        return {"simulated": True, "source": "SIMULATED", "temperature": temp}

    async def change_temperature(self, temp: int, covered: bool = True) -> dict[str, Any]:
        """SIMULATED: step the remote's setpoint to `temp`. Uncovered, every intermediate step is heard by the
        receiver (real remotes transmit as you step); covered, nothing is heard."""
        self.ac.bits(temp)
        if type(covered) is not bool:
            raise ValueError("covered must be a boolean")
        heard: list[int] = []
        step = 1 if temp > self.ac.temp else -1
        while self.ac.temp != temp:
            self.ac.temp += step
            if not covered:
                await self._hear([(self.ac.frame(self.ac.temp), 0)])
                heard.append(self.ac.temp)
                await self.clock.sleep_ms(300)
        return {"simulated": True, "source": "SIMULATED", "heard": heard}

    # ------------------------------------------------------------------ node lifecycle (simulator controls)
    def restart_node_a(self) -> None:
        """Power-cycle Node A: new boot id, seq 0, quarantine, no experiment, staged uploads gone; storage kept."""
        self.node.reboot()
        if self.connected:
            self._transport_lost()

    def restart_node_b(self) -> None:
        if self.node_b:
            self.node_b.reboot()

    def set_b_wifi(self, up: bool) -> None:
        if self.node_b:
            self.node_b.wifi_up = up

    # ------------------------------------------------------------------ test synchronisation
    async def settle(self, max_steps: int = 20000) -> None:
        """Let any in-flight node action finish and every resulting line reach the event consumer."""
        step = 0 if self.clock.manual else 0.005
        for _ in range(max_steps):
            if self.node.pending_decision and self.clock.manual and not self.node.acquiring:
                self.clock.advance(max(0, self.node.last_cap_end + 700 - self.clock.now_ms()))
            if not self.node.busy and not self.node.tasks and not self.node.pending_decision:
                break
            await asyncio.sleep(step)
        else:
            raise TimeoutError("simulated node did not settle")
        for _ in range(max_steps):
            with self._inbox_lock:
                idle = not self._inbox and not self._drain_scheduled
            if idle and self._consumed >= self._enqueued and not self._events:
                return
            await asyncio.sleep(0)
        raise TimeoutError("simulated event consumer did not settle")
