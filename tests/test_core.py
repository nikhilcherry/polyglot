"""Original core guarantees exercised through the finale's receive-only interfaces."""
import asyncio

import pytest
from aiohttp.test_utils import TestClient, TestServer

from polyglot import nlrule, protocol
from polyglot.daemon import Polyglot, make_app
from polyglot.hub import SimHub
from polyglot.rules import TriggerEngine
from polyglot.simnode import SimClock
from polyglot.simremote import SimCallButton

CALL = SimCallButton.CODE
OTHER = {**CALL, "value": "0xA91"}
RULE = [1, 1, 1, 2, 240, 1]


def test_wire_roundtrip():
    session = "a" * 32
    line = protocol.encode_request("code_put", 7, session, slot=1, code=CALL)
    assert protocol.parse_request(line.rstrip(b"\n")) == {
        "op": "code_put", "req": 7, "session": session, "slot": 1, "code": CALL,
    }
    for data in (b"boot: debug text", b'{"op":"tx","req":1}'):
        with pytest.raises(protocol.ProtocolError):
            protocol.parse_request(data)


def test_fixed_code_accepted_rolling_refused(tmp_path):
    async def case():
        pg = Polyglot(SimHub(clock=SimClock(manual=True)), tmp_path)
        await pg.connect()
        try:
            for i, (label, second, accepted) in enumerate([
                ("mixed", OTHER, False), ("call_button", CALL, True),
            ]):
                await pg.learn(label)
                for j, code in enumerate((CALL, second)):
                    start = pg.hub.clock.now_ms() + i * 3000 + j * 1000
                    await pg.on_event({"ev": "rx", "node": "A", "seq": None, "code": code,
                                       "start_ms": start, "end_ms": start + 50, "repeat": False})
                assert (label in pg.store.state["signals"]) is accepted
            with pytest.raises(protocol.ProtocolError):
                protocol.validate_code({"proto": "KeeLoq", "bits": 32, "value": "0x11111111"})
        finally:
            await pg.close()
    asyncio.run(case())


def test_engine_matches_and_debounces():
    e = TriggerEngine({1: CALL}, {}, {1: RULE})
    assert e.observe(1000, 1020, CALL, None).rule == 1
    assert e.observe(1300, 1320, CALL, None).gated
    assert e.observe(2100, 2120, CALL, None).rule == 1
    assert not e.observe(3100, 3120, OTHER, None).fired


def test_offline_daemon_retries_without_rewriting_unchanged_state(tmp_path, monkeypatch):
    async def case():
        pg = Polyglot(SimHub(), tmp_path)
        retried = asyncio.Event()
        opens = 0

        async def offline():
            nonlocal opens
            opens += 1
            if opens > 1:
                retried.set()
            raise OSError("unplugged")

        monkeypatch.setattr(pg.hub, "_open", offline)
        await pg.start()
        try:
            writes = pg.store.db.total_changes
            listener = asyncio.Event()
            pg.listeners.add(listener)
            await asyncio.wait_for(retried.wait(), 5)
            assert pg.store.db.total_changes == writes
            assert not listener.is_set()
        finally:
            await asyncio.wait_for(pg.close(), 2)

    asyncio.run(case())


def test_nl_parser_uses_only_taught_names():
    sentence = "When the call button is pressed, turn on Amma's light"
    assert nlrule.parse(sentence, ["call_button"]) == {"trigger": "call_button", "action": "amma_light_on"}
    with pytest.raises(ValueError):
        nlrule.parse(sentence, [])
    with pytest.raises(ValueError):
        nlrule.parse("When the call button is pressed, unlock the front door", ["call_button"])


async def learn_and_propose(client, hub):
    tool = {"X-Polyglot-Client": "mcp"}
    resp = await client.post("/api/learn", json={"name": "call_button"}, headers=tool)
    assert resp.status == 200
    for _ in range(2):
        hub.clock.advance(1000)
        await hub.press("call_button")
        fence = await hub.request("list")
        await hub.wait_consumed(fence.event_cursor)
    resp = await client.post("/api/rules/propose", json={"trigger": "call_button", "action": "amma_light_on"},
                             headers=tool)
    assert resp.status == 200
    draft = (await resp.json())["draft"]
    assert draft["status"] == "pending" and not (await hub.request("list"))["rules"]
    return "/api/drafts/" + draft["id"] + "/approve"


def test_end_to_end_on_simulated_hub(tmp_path):
    async def case():
        path = tmp_path / "nodes"
        hub = SimHub(node_dir=path, clock=SimClock(manual=True))
        pg = Polyglot(hub, tmp_path / "server")
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            approve = await learn_and_propose(client, hub)
            denied = await client.post("/api/send", json={"name": "garage_door"}, headers={"X-Polyglot-Client": "mcp"})
            assert denied.status == 400
            human = {"Origin": str(client.make_url("/")).rstrip("/"), "X-Polyglot-Human": pg.human_token}
            assert (await (await client.post(approve, json={}, headers=human)).json())["draft"]["status"] == "active"
            assert (await hub.request("list"))["rules"] == [RULE]
        # A new pair of simulated nodes boots using only its own storage.
        offline = SimHub(node_dir=path, clock=SimClock(manual=True))
        offline.clock.advance(8000)
        await offline.press("call_button", repeats=2)
        await offline.settle()
        assert offline.net.all_on()
        assert all(b.log.count(("setPilot", True)) == 1 for b in offline.net.bulbs.values())
        assert all(not b.log for b in offline.net.unlisted.values())
    asyncio.run(case())


def test_approval_endpoint_requires_the_page_token(tmp_path):
    async def case():
        hub = SimHub(clock=SimClock(manual=True))
        pg = Polyglot(hub, tmp_path)
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            approve = await learn_and_propose(client, hub)
            origin = str(client.make_url("/")).rstrip("/")
            for headers in ({}, {"Origin": origin}, {"X-Polyglot-Client": "mcp"}):
                assert (await client.post(approve, json={}, headers=headers)).status == 403
            assert not (await hub.request("list"))["rules"]
            headers = {"Origin": origin, "X-Polyglot-Human": pg.human_token}
            reply = await client.post(approve, json={}, headers=headers)
            assert reply.status == 200 and (await reply.json())["draft"]["status"] == "active"
            assert (await hub.request("list"))["rules"] == [RULE]
    asyncio.run(case())


def test_exact_teaching_ignores_a_delayed_pre_request_press(tmp_path):
    async def case():
        clock = SimClock(manual=True)
        pg = Polyglot(SimHub(clock=clock), tmp_path)
        await pg.connect()
        try:
            fence = clock.now_ms()
            await pg.learn("call_button")
            for offset, count in [(-2500, 0), (1000, 1), (2000, 2)]:
                await pg.on_event({"ev": "rx", "node": "A", "seq": None, "code": CALL,
                                   "start_ms": fence + offset, "end_ms": fence + offset + 50,
                                   "repeat": False})
                assert pg.store.state["learning"]["captures"] == count
                assert ("call_button" in pg.store.state["signals"]) == (count == 2)
        finally:
            await pg.close()
    asyncio.run(case())


def test_dashboard_connection_waits_for_initial_inventory(tmp_path, monkeypatch):
    async def run():
        hub = SimHub()
        pg = Polyglot(hub, tmp_path)
        list_started = asyncio.Event()
        release = asyncio.Event()
        write = hub._write

        async def hold_inventory(line):
            if protocol.parse_request(line.rstrip(b"\n"))["op"] == "list":
                list_started.set()
                await release.wait()
            await write(line)

        monkeypatch.setattr(hub, "_write", hold_inventory)
        task = asyncio.create_task(pg.connect())
        try:
            await asyncio.wait_for(list_started.wait(), 2)
            assert hub.hello and hub.connected
            state = pg.snapshot()
            assert not state["connected"] and state["build"] is None and state["rule_storage"] is None
            release.set()
            await task
            assert pg.snapshot()["connected"]
        finally:
            release.set()
            await asyncio.gather(task, return_exceptions=True)
            await pg.close()

    asyncio.run(run())
