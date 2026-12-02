"""Use the daemon and page approval against two compiled nodes with independent file flash."""
import asyncio
from contextlib import ExitStack
import json
from pathlib import Path
import subprocess

from aiohttp.test_utils import TestClient, TestServer
import pytest

from polyglot.daemon import Polyglot, make_app
from polyglot.hub import Hub
from polyglot.simremote import SimAC, SimCallButton

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
NODE = ROOT / "firmware/node"


@pytest.fixture(scope="module")
def native_room(tmp_path_factory):
    binary = tmp_path_factory.mktemp("native-room") / "room"
    modules = ["capture", "capture_event", "capture_decode", "frame", "matcher", "matcher_gate",
               "messages", "rules", "ac_ir", "serial_api", "store", "wiz"]
    src = NODE / "src"
    subprocess.run([
        "g++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{src}",
        f"-I{NODE / 'include'}", f"-I{NODE / 'test'}", HERE / "room.cpp",
        src / "app/finale_capture.cpp", src / "app/finale_usb.cpp",
        *(src / "polyglot" / f"{m}.cpp" for m in modules),
        *sorted((src / "link").glob("*.cpp")), *sorted((src / "protocol").glob("*.cpp")),
        "-lcrypto", "-o", binary,
    ], check=True, timeout=120)
    return binary


class NativeHub(Hub):
    simulated = True
    SOURCE = "SIMULATED"

    def __init__(self, args):
        super().__init__()
        self.args = args

    async def _open(self):
        self.child = await asyncio.create_subprocess_exec(
            *self.args, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
        )
        self.reader = asyncio.create_task(self._read_usb())

    async def _read_usb(self):
        while chunk := await self.child.stdout.read(1024):
            self._ingest(chunk)

    async def envelope(self, prefix, data):
        self.child.stdin.write(prefix + b" " + data)
        await self.child.stdin.drain()

    async def _write(self, line):
        await self.envelope(b"U", line)

    async def press(self, timings):
        await self.envelope(b"P", wave(timings))

    async def _close(self):
        self.child.stdin.close()
        assert await asyncio.wait_for(self.child.wait(), 10) == 0
        await self.reader


def wave(timings):
    return (" ".join(map(str, timings)) + "\n").encode()


def test_usb_receiver_status_and_removed_transmit_command(native_room, tmp_path):
    session = "1" * 32
    def command(req, op, **fields):
        return "U " + json.dumps(dict(req=req, session=session, op=op, **fields)) + "\n"

    transcript = (command(1, "hello") + command(2, "ac_status") +
                  command(3, "experiment_start", experiment="a" * 32) + "P 500\n" +
                  command(4, "ac_send", setting=24) + command(5, "ac_status"))
    result = subprocess.run([native_room, tmp_path / "node-a", tmp_path / "node-b",
                             "fresh", "40501", "40502", "40503"], input=transcript,
                            text=True, capture_output=True, check=True, timeout=15)
    messages = [json.loads(line) for line in result.stdout.splitlines()]
    replies = {m["req"]: m for m in messages if m["ev"] == "reply"}
    assert replies[3]["ok"]
    assert replies[4]["error"] == "unknown_op"
    status = dict(ev="reply", session=session, ok=True, seen=None)
    assert replies[2] == dict(status, req=2, captures=0, last_count=0)
    assert replies[5] == dict(status, req=5, captures=1, last_count=1)


@pytest.mark.parametrize("credit", [None, 0, 7], ids=["writable", "stalled", "partial"])
@pytest.mark.parametrize("trigger", ["call_button", "temperature"])
def test_restart_without_laptop_confirms_three_loopback_bulbs(native_room, tmp_path, monkeypatch, trigger, credit):
    # Use the actual independent WiZ peers from the UDP tests with fresh sockets.
    monkeypatch.syspath_prepend(str(ROOT / "tests/wiz_native"))
    from test_wiz_udp import Bulb

    async def run(peers):
        args = [native_room, tmp_path / "node-a", tmp_path / "node-b"]
        ports = [str(b.sock.getsockname()[1]) for b in peers]
        hub = NativeHub([*args, "fresh", *ports])
        pg = Polyglot(hub, tmp_path / "laptop")
        waveform = SimCallButton().frame().timings
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            tool = {"X-Polyglot-Client": "mcp"}
            human = {"Origin": str(client.make_url("/")).rstrip("/"), "X-Polyglot-Human": pg.human_token}
            async def post(path, fields, role):
                response = await client.post(path, json=fields, headers=role)
                result = await response.json()
                assert response.status == 200 and result["simulated"], result
                return result
            if trigger == "call_button":
                await post("/api/learn", {"name": "call_button"}, tool)
                for _ in range(2):
                    await hub.press(waveform)
                    await pg.ordered("list")
                condition = {"trigger": "call_button"}
                negative = [waveform[:25]]  # One Sony frame cannot establish a complete press.
                slot = 1
            else:
                remote = SimAC()
                await post("/api/experiment/start", {}, tool)
                for t in (18, 21, 28):
                    for _ in range(2):
                        r = (await post("/api/experiment/capture", {"temperature": t}, tool))["request"]
                        await hub.press(remote.frame(t).timings)
                        await pg.ordered("list")
                        seq = pg.snapshot()["experiment"]["request"]["seq"]
                        await post("/api/experiment/confirm",
                                   {"request_id": r["request_id"], "temperature": t, "seq": seq}, human)
                lock = (await post("/api/prediction/lock", {"temperature": 25}, tool))["lock"]
                await post("/api/prediction/check", {}, human)
                await hub.press(remote.frame(25).timings)
                await pg.ordered("list")
                await pg.experiments.close_attempt()
                checked = pg.snapshot()["experiment"]["attempts"][lock["lock_hash"]][0]
                assert checked["result"] == "MATCH" and checked["actual"] == lock["parts"]
                await post("/api/experiment/stop", {}, human)
                condition = {"range": {"below": 24}}
                waveform = remote.frame(22).timings
                negative = [remote.frame(24).timings, remote.frame(22, fan=3).timings,
                            remote.frame(22, mode="heat").timings, remote.frame(22, power=False).timings]
                slot = 33
            draft = (await post("/api/rules/propose", {**condition, "action": "amma_light_on"}, tool))["draft"]
            assert draft["status"] == "pending"
            assert not (await pg.ordered("list"))["rules"]
            approved = await post(f"/api/drafts/{draft['id']}/approve", {}, human)
            assert approved["draft"]["status"] == "active"
            assert (await pg.ordered("list"))["rules"] == [[1, 1, slot, 2, 240, 1]]
        assert all(not b.writes for b in peers)

        # Both C++ nodes restart with only their own partition images. There is
        # no HTTP server or USB command here. P supplies a GPIO timing vector.
        async def answer_bulbs():
            while True:
                for bulb in peers:
                    bulb.pump()
                await asyncio.sleep(.0005)
        server = asyncio.create_task(answer_bulbs())
        child = None
        try:
            child = await asyncio.create_subprocess_exec(
                *args, "existing", *ports, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE,
            )
            async def settled(inputs):
                child.stdin.write(inputs + b"T\n")
                await child.stdin.drain()
                assert await asyncio.wait_for(child.stderr.readline(), 10) == b"settled\n"

            # A different valid Sony button supplies a decoded diagnostic line.
            other = SimCallButton()
            other.CODE = {**other.CODE, "value": "0xA91"}
            if credit is not None:
                child.stdin.write(f"C {credit}\n".encode())
            await settled(b"P " + wave(other.frame().timings))
            if credit:
                prefix = await asyncio.wait_for(child.stdout.readexactly(credit), 5)
                assert prefix == b'{"ev":"'
            else:
                prefix = b""
            await settled(b"".join(b"P " + wave(control) for control in negative))
            # A differing continuation invalidates what would have been a matching press.
            await settled(b"F " + wave(waveform) + b"F 500 600 700\n")
            assert all(not b.writes for b in peers)
            await settled(b"P " + wave(waveform))
            assert all(len(b.writes) == 1 for b in peers), "rule must run before USB recovers"
            suffix, _ = await asyncio.wait_for(child.communicate(b"C -1\nT\n"), 10)
            out = prefix + suffix
            assert child.returncode == 0
        finally:
            if child and child.returncode is None:
                child.stdin.close()
                await asyncio.wait_for(child.wait(), 10)
            server.cancel()
            await asyncio.gather(server, return_exceptions=True)
        events = list(map(json.loads, out.splitlines()))
        if credit == 7:
            assert events[0]["ev"] == "rx" and events[0]["code"] == other.CODE
        stages = [event for event in events if event["ev"] == "fire"]
        assert [e["stage"] for e in stages] == ["heard", "sent", "delivered", "confirmed"]
        assert len({e["request_id"] for e in stages}) == 1
        assert all(e["rule"] == 1 and e["action"] == 240 for e in stages)
        assert all(len(b.writes) == 1 and b.state and len(b.reads) >= 2 for b in peers)

    with ExitStack() as stack:
        asyncio.run(run([Bulb(stack, n) for n in range(3)]))
