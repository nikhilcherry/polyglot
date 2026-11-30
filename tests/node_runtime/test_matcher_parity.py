"""Run the same stored rules and generated NEC presses on the firmware and SimHub."""
import asyncio
from contextlib import ExitStack
from unittest.mock import patch

from polyglot.hub import SimHub
from polyglot.rules import encode_matcher
from polyglot.simnode import SimClock
from polyglot.simremote import Frame
from test_room import NativeHub, ROOT, native_room, wave

CODE = {"proto": "NEC", "bits": 32, "value": "0x20DF40BF"}
BITS = f"{int(CODE['value'], 16):032b}"


def signal(header=9000, code=CODE):
    timings = [header, 4500]
    for bit in f"{int(code['value'], 16):032b}":
        timings.extend((560, 1690 if bit == "1" else 560))
    return Frame(timings + [560], code)


def table(temperature, header_hi):
    profile = {"mark": [400, 700], "zero": [400, 700], "one": [1500, 1900], "gap": [6000, 40000],
               "parts": [{"bits": 32, "header": [[8000, header_hi], [4000, 5000]], "stop": True}]}
    return encode_matcher(profile, [(temperature, [BITS])])


async def exercise(hub, press):
    events = []

    async def collect(event):
        if event["ev"] == "fire" and event["stage"] == "heard":
            events.append((event["rule"], event["action"]))

    async def check(label, expected, *frames):
        start = len(events)
        await press(frames or (signal(),))
        fence = await hub.request("list")
        await hub.wait_consumed(fence.event_cursor)
        results[label] = events[start:]
        wanted[label] = expected

    results, wanted = {}, {}
    hub.on_event = collect
    await hub.start()
    try:
        await hub.upload_matcher(33, table(22, 10000))
        await hub.request("rule_put", rule=[1, 4, 33, 2, 240, 1])
        await check("first table", [(4, 240)])
        await hub.upload_matcher(34, table(23, 9100))
        await check("stored conflict", [(4, 240)])
        rule2 = [1, 2, 34, 2, 241, 1]
        await hub.request("rule_put", rule=rule2)
        await check("active conflict", [])
        await hub.request("rule_del", id=2)
        assert len((await hub.request("list"))["matchers"]) == 2
        await check("retained after deletion", [(4, 240)])
        await hub.request("rule_put", rule=rule2)
        await hub.request("code_put", slot=1, code=CODE)
        await hub.request("rule_put", rule=[1, 9, 1, 2, 241, 1])
        await check("exact survives conflict", [(9, 241)])
        # The high header still decodes as the same NEC button, but only table 33 accepts it.
        await check("conflict on continuation", [(9, 241)], signal(9500), signal(), signal(9500))
        await check("conflict on first frame", [(9, 241)], signal(), signal(9500))
        marker = [9000, 2250, 560]
        await check("NEC repeat marker", [(9, 241)], signal(9500), Frame(marker, None))
        await check("NEC marker train", [(9, 241)], signal(9500), Frame(marker + [30000] + marker, None))
        await check("orphan marker", [], Frame(marker, None))
        other = signal(code={**CODE, "value": "0x20DF10EF"})
        await check("changed exact", [], signal(), other, Frame(marker, None), signal())
        unknown = Frame([500, 600, 700], None)
        await check("exact identity lost", [], signal(), unknown, signal())
        await check("exact first seen late", [], unknown, signal())
        await hub.request("rule_del", id=2)
        await hub.upload_matcher(34, table(22, 9100))
        await hub.request("rule_put", rule=rule2)
        await check("agreeing active tables", [(2, 241)], signal(), signal())
        assert results == wanted
    finally:
        await hub.stop()


def test_simulated_matcher_conflicts():
    hub = SimHub(clock=SimClock(manual=True))

    async def press(frames):
        hub.clock.advance(700)
        with patch.object(hub.call_button, "frame", side_effect=frames):
            await hub.press("call_button", repeats=len(frames) - 1)
        await hub.settle()

    asyncio.run(exercise(hub, press))


def test_native_matcher_conflicts(native_room, tmp_path, monkeypatch):
    monkeypatch.syspath_prepend(str(ROOT / "tests/wiz_native"))
    from test_wiz_udp import Bulb

    async def run(peers):
        hub = NativeHub([native_room, tmp_path / "a", tmp_path / "b", "fresh",
                         *(str(b.sock.getsockname()[1]) for b in peers)])

        async def press(frames):
            for frame in frames:
                await hub.envelope(b"F", wave(frame.timings))
            hub.child.stdin.write(b"T\n")

        async def serve():
            while True:
                for bulb in peers:
                    bulb.pump()
                await asyncio.sleep(.0005)

        server = asyncio.create_task(serve())
        try:
            await exercise(hub, press)
        finally:
            server.cancel()
            await asyncio.gather(server, return_exceptions=True)

    with ExitStack() as stack:
        asyncio.run(run([Bulb(stack, i) for i in range(3)]))
