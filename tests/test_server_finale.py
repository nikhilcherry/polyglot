import asyncio
from contextlib import asynccontextmanager

import pytest
from aiohttp.test_utils import TestClient, TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.hub import HubError, SimHub
from polyglot.server_store import StateError
from polyglot.simnode import SimClock


@asynccontextmanager
async def room(path):
    h = SimHub(node_dir=path / "nodes", clock=SimClock(manual=True), timeout_scale=0.02)
    pg = Polyglot(h, path)
    await pg.connect()
    try:
        yield pg, h
    finally:
        await pg.close()


async def press(pg, t=None, **faults):
    h = pg.hub
    h.clock.advance(1000)
    if t is None:
        await h.press("call_button", **faults)
    else:
        await h.press_temperature(t, **faults)
    await pg.ordered("list")


async def teach(pg):
    e = pg.experiments
    await e.start()
    for t in [18, 21, 28]:
        for _ in range(2):
            r = await e.request(t)
            await press(pg, t)
            pg.hub.clock.advance(700)
            await e.confirm(r["request_id"], r["seq"], t)
    return e


async def exact_draft(pg):
    await pg.learn("call_button")
    await press(pg)
    await press(pg)
    return await pg.rules.propose({"trigger": "call_button", "action": "amma_light_on"}, "MCP")


def test_real_solver_and_matcher_save(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            lock = await e.lock(25)
            assert len(lock["bits"]) == 48
            assert len(lock["parts"]) == 2
            a = await e.arm()
            await press(pg, 25)
            await e.close_attempt()
            assert a["status"] == "closing"  # held-frame continuation window has not closed
            h.clock.advance(700)
            await e.close_attempt()
            assert (a["result"], a["actual"]) == ("MATCH", lock["parts"])
            d = await pg.rules.propose({"range": {"below": 24}, "action": "amma_light_on"}, "MCP")
            assert (
                "18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered."
                in d["readback"]
            )
            with pytest.raises(StateError, match="stop_experiment_first"):
                await pg.rules.approve(d["id"])
            await e.stop()
            saved = await pg.rules.approve(d["id"])
            assert saved["status"] == "active"
            assert [r["source"] for r in d["rows"]].count("predicted") == 4
            await press(pg, 22)
            await h.settle()
            await pg.ordered("list")
            assert any(ev.get("stage") == "confirmed" for ev in pg.snapshot()["activity"])
            assert len(pg.snapshot()["experiment"]["heard"]) == 7
            assert await pg.rules.reset() == "confirmed"
            assert pg.snapshot()["rules"] == []
            assert (await pg.ordered("list"))["matchers"]
            assert e.public()["attempts"][lock["lock_hash"]][0]["result"] == "MATCH"

    asyncio.run(go())


@pytest.mark.parametrize(
    ("actual", "result"), [(24, "MISMATCH"), (21, "INVALID: ALREADY HEARD"), (None, "BAD CAPTURE")]
)
def test_first_check_is_visible_and_immutable(tmp_path, actual, result):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            lock = await e.lock(25)
            a = await e.arm()
            if actual is None:
                await press(pg, 25, truncated=True)
            else:
                await press(pg, actual)
            h.clock.advance(700)
            await e.close_attempt()
            assert a["result"] == result
            if e.exp["status"] == "running":
                b = await e.arm()
                await press(pg, 25)
                h.clock.advance(700)
                await e.close_attempt()
                assert b["result"] == "MATCH"
                assert len(e.public()["attempts"][lock["lock_hash"]]) == 2
                with pytest.raises(StateError, match="clean_prediction_check_required"):
                    await pg.rules.propose({"range": {"below": 24}, "action": "amma_light_on"}, "MCP")
            assert a["result"] == result

    asyncio.run(go())


def test_refuse_heard_then_restart_invalidates(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            await press(pg, 25)
            h.clock.advance(700)
            with pytest.raises(StateError, match="already_heard"):
                await e.lock(25)
        async with room(tmp_path) as (pg, h):
            assert pg.snapshot()["experiment"]["status"] == "invalid"
            assert len(pg.snapshot()["experiment"]["heard"]) == 7

    asyncio.run(go())


def test_lost_raw_fence_and_label_binding(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = pg.experiments
            await e.start()
            r = await e.request(18)
            await press(pg, 18)
            h.clock.advance(700)
            with pytest.raises(StateError, match="capture_request_mismatch"):
                await e.confirm(r["request_id"], r["seq"], 21)
            await e.confirm(r["request_id"], r["seq"], 18)
            await press(pg, 21, capture_loss=True)
            with pytest.raises(StateError):
                await e.fence()
            assert e.exp["status"] == "invalid"

    asyncio.run(go())


def test_exact_save_lost_reply_delete_reset(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            d = await exact_draft(pg)
            h.faults.arm("drop_reply", op="rule_put")
            assert (await pg.rules.approve(d["id"]))["status"] == "active"
            h.faults.arm("drop_reply", op="rule_del")
            assert (await pg.rules.delete(1))["status"] == "deleted"
            d = await pg.rules.propose({"trigger": "call_button", "action": "amma_light_off"}, "MCP")
            h.faults.arm("disconnect_after", op="rule_put")
            with pytest.raises(HubError):
                await pg.rules.approve(d["id"])
            assert pg.rules.draft(d["id"])["status"] == "saving"
            await pg.connect()
            assert pg.rules.draft(d["id"])["status"] == "active"
            h.faults.arm("disconnect_after", op="rules_clear")
            with pytest.raises(HubError):
                await pg.rules.reset()
            assert "reset_outcome_unknown" in pg.snapshot()["drift"]
            await pg.connect()
            assert not pg.snapshot()["rules"]
            assert pg.snapshot()["signals"][0]["name"] == "call_button"

    asyncio.run(go())


def test_frame_between_lock_fences_refuses_publication_and_freezes_training(tmp_path, monkeypatch):
    async def go():
        async with room(tmp_path) as (pg, _hub):
            e = await teach(pg)
            fence = e.fence

            async def insert_capture():
                if e.exp["prepared"]:
                    await press(pg, 25)
                return await fence()

            monkeypatch.setattr(e, "fence", insert_capture)
            with pytest.raises(StateError, match="lock_fence_changed"):
                await e.lock(25)
            assert e.exp["prepared"] and not e.exp["lock"]
            with pytest.raises(StateError, match="training_frozen"):
                await e.request(22)

    asyncio.run(go())


def test_click_to_fence_capture_must_be_counted_and_cannot_be_retried_silently(tmp_path, monkeypatch):
    async def go():
        async with room(tmp_path) as (pg, _hub):
            e = await teach(pg)
            lock = await e.lock(25)
            original = e.fence

            async def racing_fence():
                await press(pg, 24)
                return await original()

            monkeypatch.setattr(e, "fence", racing_fence)
            attempt = await e.arm()
            assert attempt["result"] == "BAD CAPTURE"
            assert attempt["seq"] == lock["seq"] + 1
            assert e.exp["attempts"][lock["lock_hash"]] == [attempt]

    asyncio.run(go())


def test_unfinished_check_survives_daemon_restart_and_orphan_is_stopped(tmp_path):
    async def go():
        hub = SimHub(clock=SimClock(manual=True))
        pg = Polyglot(hub, tmp_path)
        await pg.connect()
        e = await teach(pg)
        lock = await e.lock(25)
        await e.arm()
        # Model abrupt process loss without running the daemon cleanup callback.
        await hub.stop()
        pg.store.close()
        restored = Polyglot(hub, tmp_path)
        try:
            await restored.connect()
            record = restored.snapshot()["experiment"]
            assert record["reason"] == "daemon_restart"
            assert record["status"] == "invalid" and record["stopped"]
            assert record["attempts"][lock["lock_hash"]][0]["result"] == "BAD CAPTURE"
            assert (await restored.ordered("list"))["experiment"] is None
        finally:
            await restored.close()

    asyncio.run(go())


def test_call_button_without_solver_and_without_server_after_save(tmp_path, monkeypatch):
    def denied(*args):
        raise AssertionError("call button tried to use the prediction worker")

    monkeypatch.setattr("polyglot.experiments.run_worker", denied)
    monkeypatch.setattr("polyglot.server_rules.run_worker", denied)

    async def go():
        async with room(tmp_path) as (pg, _hub):
            draft = await exact_draft(pg)
            assert (await pg.rules.approve(draft["id"]))["status"] == "active"
        restored = SimHub(node_dir=tmp_path / "nodes", clock=SimClock(manual=True))
        restored.clock.advance(7000)
        await restored.press("call_button")
        await restored.settle()
        assert restored.node_b.actions_run == 1
        assert restored.node.fire_log[-1]["rule"] == 1
        assert restored.net.all_on()

    asyncio.run(go())


@pytest.mark.parametrize("delay, qualifies", [(1, False), (699, False), (700, True)])
def test_first_teaching_press_needs_proved_release_across_start(tmp_path, delay, qualifies):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = pg.experiments
            await e.start()
            await press(pg, 18)
            await e.stop()
            await e.start()
            # The request's own fence is only 1 ms before the first edge.
            h.clock.advance(delay - 1)
            request = await e.request(18)
            h.clock.advance(1)
            await h.press_temperature(18)
            await pg.ordered("list")
            h.clock.advance(701)
            if qualifies:
                await e.confirm(request["request_id"], request["seq"], 18)
                assert e.public()["taught"][0]["seqs"] == [request["seq"]]
            else:
                with pytest.raises(StateError, match="capture_request_mismatch"):
                    await e.confirm(request["request_id"], request["seq"], 18)
                assert e.public()["taught"] == []
                assert e.public()["heard"][0]["seq"] == request["seq"]
                replacement = await e.request(18)
                h.clock.advance(1)
                await h.press_temperature(18)
                await pg.ordered("list")
                h.clock.advance(701)
                await e.confirm(replacement["request_id"], replacement["seq"], 18)
                assert e.public()["taught"][0]["seqs"] == [request["seq"] + 1]

    asyncio.run(go())


def test_ambiguous_check_waits_for_release_after_last_adjoining_frame(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            lock = await e.lock(25)
            attempt = await e.arm()
            await press(pg, 25)
            h.clock.advance(500)
            await h.press_temperature(24)
            h.clock.advance(500)
            await h.press_temperature(25)
            await pg.ordered("list")
            last_edge = e.public()["heard"][-1]["end_ms"]
            h.clock.advance(last_edge + 699 - h.clock.now_ms())
            await e.close_attempt()
            assert (attempt["status"], attempt["result"]) == ("closing", None)
            h.clock.advance(1)
            await e.close_attempt()
            assert (attempt["seq"], attempt["result"]) == (lock["seq"] + 1, "BAD CAPTURE")

    asyncio.run(go())


def test_new_teaching_clears_provisional_solution(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            assert (await e.solve(25))["status"] == "PREDICTED"
            for _ in range(2):
                r = await e.request(24)
                await press(pg, 24, mode="dry")
                h.clock.advance(701)
                await e.confirm(r["request_id"], r["seq"], 24)
                assert pg.snapshot()["experiment"]["solution"] is None
            assert (await e.solve(25))["status"] == "ABSTAIN"

    asyncio.run(go())


def test_stop_unanswered_check_and_restart_into_exact_backup(tmp_path, monkeypatch):
    def disabled(*args):
        raise AssertionError("exact backup used prediction worker")

    async def go():
        h = SimHub(node_dir=tmp_path / "nodes", clock=SimClock(manual=True))
        pg = Polyglot(h, tmp_path)
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            e = await teach(pg)
            lock = await e.lock(25)
            first = await e.arm()
            await press(pg, 24)
            h.clock.advance(700)
            await e.close_attempt()
            assert first["result"] == "MISMATCH"
            prior = dict(first)
            waiting = await e.arm()
            human = {"Origin": str(client.make_url("/")).rstrip("/"), "X-Polyglot-Human": pg.human_token}
            response = await client.post("/api/experiment/stop", json={}, headers=human)
            assert response.status == 200
            stopped = (await response.json())["experiment"]
            assert stopped["stopped"] and stopped["status"] == "stopped"
            assert (await pg.ordered("list"))["experiment"] is None
            assert waiting["status"] == "cancelled"
            assert waiting["reason"] == "stopped_before_first_press"
            assert waiting["seq"] is waiting["actual"] is waiting["result"] is None
            assert stopped["attempts"][lock["lock_hash"]] == [prior, waiting]
            assert stopped["locks"] == [lock]
            assert len(stopped["heard"]) == lock["seq"] + 1
            history = await client.get(f"/api/history/{stopped['id']}")
            assert (await history.json())["experiment"] == stopped
        monkeypatch.setattr("polyglot.experiments.run_worker", disabled)
        monkeypatch.setattr("polyglot.server_rules.run_worker", disabled)
        async with room(tmp_path) as (pg, h):
            assert pg.snapshot()["experiment"] == stopped
            draft = await exact_draft(pg)
            assert (await pg.rules.approve(draft["id"]))["status"] == "active"
            h.clock.advance(7000)
            await press(pg)
            await h.settle()
            assert h.net.all_on()
            assert pg.snapshot()["experiment"] == stopped

    asyncio.run(go())


@pytest.mark.parametrize("settled, expected", [(True, "MISMATCH"), (False, "BAD CAPTURE")])
def test_first_press_racing_stop_owns_original_attempt(tmp_path, monkeypatch, settled, expected):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            lock = await e.lock(25)
            waiting = await e.arm()
            ordered = pg.ordered

            async def press_at_stop(op, **fields):
                if op == "experiment_stop":
                    h.clock.advance(1)
                    await h.press_temperature(24)
                    if settled:
                        h.clock.advance(700)
                        await h.press_temperature(25)
                        h.clock.advance(700)
                return await ordered(op, **fields)

            monkeypatch.setattr(pg, "ordered", press_at_stop)
            stopped = await e.stop()
            assert waiting["status"] == "finished"
            assert (waiting["seq"], waiting["result"]) == (lock["seq"] + 1, expected)
            if settled:
                assert waiting["actual"] and waiting["actual"] != lock["parts"]
            else:
                assert waiting["reason"] == "stopped_before_release"
            assert stopped["attempts"][lock["lock_hash"]] == [waiting]
            assert stopped["heard"][lock["seq"]]["seq"] == waiting["seq"]
            assert stopped["stopped"]

    asyncio.run(go())


def test_unverified_stop_keeps_check_interruption_visible(tmp_path):
    async def go():
        async with room(tmp_path) as (pg, h):
            e = await teach(pg)
            lock = await e.lock(25)
            attempt = await e.arm()
            h.faults.arm("drop_reply", op="experiment_stop")
            with pytest.raises(HubError):
                await e.stop()
            record = pg.snapshot()["experiment"]
            assert record["status"] == "invalid"
            assert attempt["result"] == "BAD CAPTURE"
            assert attempt["reason"] == "capture_loss"
            assert record["attempts"][lock["lock_hash"]] == [attempt]

    asyncio.run(go())
