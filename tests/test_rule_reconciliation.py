import asyncio
import json
import multiprocessing
import os
from contextlib import asynccontextmanager

import pytest
from aiohttp.test_utils import TestClient, TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock
from test_server_finale import exact_draft, press, teach


def daemon(path):
    hub = SimHub(node_dir=path / "nodes", clock=SimClock(manual=True), timeout_scale=0.035)
    return Polyglot(hub, path)


@asynccontextmanager
async def room(path):
    pg = daemon(path)
    async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
        human = {"Origin": str(client.make_url("/")).rstrip("/"), "X-Polyglot-Human": pg.human_token}
        yield pg, client, human


async def approve(pg, client, human):
    draft = await exact_draft(pg)
    response = await client.post(f"/api/drafts/{draft['id']}/approve", json={}, headers=human)
    assert response.status == 200
    approved = (await response.json())["draft"]
    assert approved["status"] == "active"
    return approved


async def projections(client, human, draft_id):
    state = await (await client.get("/api/state")).json()
    rules = await (await client.get("/api/rules", params={"id": draft_id},
                                    headers={"X-Polyglot-Client": "mcp"})).json()
    async with client.ws_connect("/ws", headers={"Origin": human["Origin"]}) as ws:
        page = await ws.receive_json()
    return [state, rules, page]


def test_clear_masks_active_during_ordered_readback(tmp_path, monkeypatch):
    async def go():
        async with room(tmp_path) as (pg, client, human):
            approved = await approve(pg, client, human)
            request = pg.hub.request
            cleared, release = asyncio.Event(), asyncio.Event()

            async def hold_clear(op, **fields):
                reply = await request(op, **fields)
                if op == "rules_clear":
                    cleared.set()
                    await release.wait()
                return reply

            monkeypatch.setattr(pg.hub, "request", hold_clear)
            reset = asyncio.create_task(client.post("/api/reset", json={}, headers=human))
            try:
                await asyncio.wait_for(cleared.wait(), 3)
                assert not pg.hub.storage.snap.rules
                for result in await projections(client, human, approved["id"]):
                    assert "reset_outcome_unknown" in result["drift"]
                    for row in [*result["drafts"], *result["rules"]]:
                        assert (row["status"], row["outcome"]) == ("unverified", "unknown")
                        assert (row["digest"], row["wire"]) == (approved["digest"], approved["wire"])
            finally:
                release.set()
                assert (await (await reset).json())["reset"] == "confirmed"
            second = await client.post("/api/reset", json={}, headers=human)
            assert (await second.json())["reset"] == "confirmed"
            state = await (await client.get("/api/state")).json()
            assert state["drafts"] == state["rules"] == state["drift"] == []
            assert [signal["name"] for signal in state["signals"]] == ["call_button"]

    asyncio.run(go())


def test_proposal_retries_after_persisted_uncertain_clear(tmp_path):
    async def go():
        proposal = {"trigger": "call_button", "action": "amma_light_off"}
        mcp = {"X-Polyglot-Client": "mcp"}
        async with room(tmp_path) as (pg, client, human):
            approved = await approve(pg, client, human)
            pending = await client.post("/api/rules/propose", json=proposal, headers=mcp)
            pending_id = (await pending.json())["draft"]["id"]
            pg.hub.faults.arm("disconnect_after", op="rules_clear")
            reset = await client.post("/api/reset", json={}, headers=human)
            assert reset.status == 503
            response = await client.post("/api/rules/propose", json=proposal, headers=mcp)
            assert response.status == 409
            assert (await response.json())["error"] == "reset_pending_retry"
            state = await (await client.get("/api/state")).json()
            assert not state["connected"] and "reset_outcome_unknown" in state["drift"]
            assert {d["id"] for d in state["drafts"]} == {approved["id"], pending_id}
            assert state["rules"][0]["outcome"] == "unknown"

        async with room(tmp_path) as (pg, client, _human):
            state = await (await client.get("/api/state")).json()
            assert state["rules"] == state["drafts"] == state["drift"] == []
            assert [s["name"] for s in state["signals"]] == ["call_button"]
            response = await client.post("/api/rules/propose", json=proposal, headers=mcp)
            assert response.status == 200
            new_id = (await response.json())["draft"]["id"]
            await pg.connect()
            state = await (await client.get("/api/state")).json()
            assert [(d["id"], d["status"]) for d in state["drafts"]] == [(new_id, "pending")]

    asyncio.run(go())


@pytest.mark.parametrize("observer", ["reset", "learn"])
def test_disabled_list_revokes_rule_across_public_views(tmp_path, observer):
    async def go():
        async with room(tmp_path) as (pg, client, human):
            approved = await approve(pg, client, human)
            pg.hub.node.alloc.healthy = False
            pg.hub.faults.arm("drop_reply", op="list")
            timed_out = await client.post("/api/reset", json={}, headers=human)
            assert timed_out.status == 503
            previous = await (await client.get("/api/state")).json()
            assert (previous["rules"][0]["status"], previous["drift"]) == ("active", [])

            data = {} if observer == "reset" else {"name": "another_button"}
            response = await client.post(f"/api/{observer}", json=data, headers=human)
            assert response.status == (409 if observer == "reset" else 200)
            for result in await projections(client, human, approved["id"]):
                assert "node_execution_disabled" in result["drift"]
                for row in [result["drafts"][0], result["rules"][0]]:
                    assert row["status"] != "active"
                    assert (row["wire"], row["digest"]) == (approved["wire"], approved["digest"])

            pg.hub.node.alloc.healthy = True
            await pg.connect()
            for result in await projections(client, human, approved["id"]):
                assert result["drift"] == []
                assert (result["rules"][0]["status"], result["rules"][0]["outcome"]) == ("active", "confirmed")

    asyncio.run(go())


def crash_during_approval(path, trigger_type, last_write):
    async def go():
        pg = daemon(path)
        await pg.connect()
        # An unrelated node-owned slot must continue to appear in drift.
        await pg.hub.request("code_put", slot=20, code={"proto": "SONY", "bits": 12, "value": "0x345"})
        if trigger_type == "code":
            draft = await exact_draft(pg)
        else:
            exp = await teach(pg)
            await exp.lock(25)
            await exp.arm()
            await press(pg, 25)
            pg.hub.clock.advance(700)
            await exp.close_attempt()
            draft = await pg.rules.propose({"range": {"below": 24}, "action": "amma_light_on"}, "MCP")
            await exp.stop()
        request = pg.hub.request

        async def crash_after_write(op, **fields):
            reply = await request(op, **fields)
            if op == last_write:
                os._exit(77)
            return reply

        pg.hub.request = crash_after_write
        await pg.rules.approve(draft["id"])

    asyncio.run(go())


@pytest.mark.parametrize(("trigger_type", "last_write", "legacy"), [
    ("code", "code_put", False),
    ("code", "rule_put", False),
    ("code", "rule_put", True),
    ("matcher", "matcher_commit", False),
    ("matcher", "rule_put", True),
])
def test_recover_only_the_verified_approved_trigger_after_process_death(tmp_path, trigger_type, last_write, legacy):
    writer = multiprocessing.get_context("spawn").Process(
        target=crash_during_approval, args=(tmp_path, trigger_type, last_write)
    )
    writer.start()
    try:
        writer.join(10)
        assert writer.exitcode == 77
    finally:
        if writer.is_alive():
            writer.kill()
            writer.join()

    if legacy:
        # Older daemons could persist the verified active rule without its inventory record.
        previous = daemon(tmp_path)
        draft = next(iter(previous.store.state["drafts"].values()))
        draft.update(status="active", outcome="confirmed")
        previous.store.state["inventory"] = {"codes": [], "matchers": []}
        previous.save()
        previous.store.close()

    async def go():
        async with room(tmp_path) as (pg, client, human):
            state = await (await client.get("/api/state")).json()
            draft = state["drafts"][0]
            expected_drift = {"unexpected_codes_slot_20"}
            if last_write != "rule_put":
                expected_drift.add("rule_1_different_or_missing")
            for result in await projections(client, human, draft["id"]):
                assert set(result["drift"]) == expected_drift
                assert result["rules"][0]["status"] == ("active" if last_write == "rule_put" else "failed")
            assert all(json.loads(line)["op"] in {"hello", "list"} for line in pg.hub.sent_lines)

        # Rules may be cleared independently of their retained triggers.
        async with room(tmp_path) as (pg, client, human):
            response = await client.post("/api/reset", json={}, headers=human)
            assert (await response.json())["reset"] == "confirmed"
            state = await (await client.get("/api/state")).json()
            assert state["drift"] == ["unexpected_codes_slot_20"]
            node = await pg.ordered("list")
            assert [row["slot"] for row in node["codes"]] == ([1, 20] if trigger_type == "code" else [20])
            assert [row["slot"] for row in node["matchers"]] == ([33] if trigger_type == "matcher" else [])

    asyncio.run(go())


def test_reconnect_waits_for_orphan_stop_before_reaffirming_rule(tmp_path, monkeypatch):
    async def go():
        async with room(tmp_path) as (pg, client, human):
            approved = await approve(pg, client, human)
            await pg.experiments.start()
            await pg.hub.stop()
            request = pg.hub.request
            stopping, release = asyncio.Event(), asyncio.Event()

            async def hold_stop(op, **fields):
                if op == "experiment_stop":
                    stopping.set()
                    await release.wait()
                return await request(op, **fields)

            monkeypatch.setattr(pg.hub, "request", hold_stop)
            async with pg.mutation:
                reconnect = asyncio.create_task(pg.connect())
                try:
                    await asyncio.wait_for(stopping.wait(), 3)
                    for result in await projections(client, human, approved["id"]):
                        assert result["rules"][0]["status"] == "unverified"
                finally:
                    release.set()
                    await reconnect
            state = await (await client.get("/api/state")).json()
            assert state["experiment"]["stopped"]
            assert state["rules"][0]["status"] == "active"

    asyncio.run(go())
