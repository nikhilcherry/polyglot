"""Ten consecutive clean SIMULATED stage runs per path, using real local HTTP routes."""

import asyncio

import pytest
from aiohttp.test_utils import TestClient, TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock


async def stage(path, prediction, seed, judge_temperature):
    nodes = path / "nodes"
    hub = SimHub(node_dir=nodes, clock=SimClock(manual=True), seed=seed)
    pg = Polyglot(hub, path / "laptop")
    async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
        origin = str(client.make_url("/")).rstrip("/")
        assert pg.human_token in await (await client.get("/")).text()
        human = {"Origin": origin, "X-Polyglot-Human": pg.human_token}
        mcp = {"X-Polyglot-Client": "mcp"}

        async def post(path, params=None, headers=mcp):
            reply = await client.post(path, json=params or {}, headers=headers)
            data = await reply.json()
            assert reply.status == 200, (path, data)
            assert data["source"] == "SIMULATED"
            return data

        async def press(**button):
            hub.clock.advance(1000)
            await post("/api/sim/press", button, human)
            hub.clock.advance(700)

        initial = await (await client.get("/api/state")).json()
        assert initial["rules"] == [] and initial["experiment"] is None
        if prediction:
            await post("/api/experiment/start")
            for temp in (18, 21, 28):
                for _ in range(2):
                    value = {"temperature": temp}
                    req = (await post("/api/experiment/capture", value))["request"]
                    await press(**value)
                    experiment = (await (await client.get("/api/experiment", headers=mcp)).json())["experiment"]
                    captured = experiment["request"]
                    assert captured["request_id"] == req["request_id"]
                    await post("/api/experiment/confirm", dict(value, request_id=req["request_id"],
                                                              seq=captured["seq"]), human)
            target = {"temperature": judge_temperature}
            solved = (await post("/api/experiment/solve", target))["solution"]
            lock = (await post("/api/prediction/lock", target))["lock"]
            assert lock["parts"] == solved["parts"]
            await post("/api/prediction/check", headers=human)
            await press(**target)
            async with asyncio.timeout(4):
                while True:
                    exp = (await (await client.get("/api/experiment", headers=mcp)).json())["experiment"]
                    attempts = exp["attempts"][lock["lock_hash"]]
                    if attempts and attempts[0].get("result"):
                        break
                    await asyncio.sleep(0.05)
            assert len(attempts) == 1 and attempts[0]["result"] == "MATCH"
            assert attempts[0]["actual"] == lock["parts"] and len(exp["heard"]) == 7
            await post("/api/experiment/stop", headers=human)
            trigger = {"range": {"below": 24}}
        else:
            await post("/api/learn", {"name": "call_button"})
            for _ in range(2):
                await press(button="call_button")
            trigger = {"trigger": "call_button"}
        draft = (await post("/api/rules/propose", dict(trigger, action="amma_light_on")))["draft"]
        if prediction:
            assert ("18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered."
                    in draft["readback"])
        assert draft["status"] == "pending"
        saved = (await post(f"/api/drafts/{draft['id']}/approve", headers=human))["draft"]
        assert saved["status"] == "active"
        assert (await (await client.get("/api/rules", headers=mcp)).json())["rules"][0]["id"] == 1

    # Fresh A, B and bulbs. The daemon is stopped; only the node storage path
    # is passed to the constructor. A fresh trigger is needed after reboot.
    reboot = SimHub(node_dir=nodes, clock=SimClock(manual=True), seed=seed)
    assert not reboot.connected and reboot.net.all_off()
    reboot.clock.advance(7000)
    if prediction:
        # Trigger with a different untaught temperature from the judge's check.
        trigger_temperature = 23 if judge_temperature == 22 else 22
        await reboot.press_temperature(trigger_temperature, repeats=2)
    else:
        await reboot.press("call_button", repeats=2)
    await reboot.settle()
    assert len(reboot.node.fire_log) == 1
    fired = reboot.node.fire_log[0]
    assert fired["rule"] == 1 and fired["action"] == 240
    if prediction:
        assert fired["temperature"] == trigger_temperature
    assert reboot.node_b.actions_run == 1 and reboot.net.all_on()
    assert len(reboot.net.bulbs) == 3
    for bulb in reboot.net.bulbs.values():
        assert bulb.log == [("setPilot", True), ("getPilot", None)]
    assert all(not bulb.on and not bulb.log for bulb in reboot.net.unlisted.values())


@pytest.mark.parametrize("prediction", [True, False], ids=["prediction", "solver-disabled-call-button"])
def test_ten_consecutive_stage_runs(tmp_path, prediction, monkeypatch):
    if not prediction:
        def solver_disabled(*args, **kwargs):
            pytest.fail("the exact stage flow called the disabled solver")
        monkeypatch.setattr("polyglot.experiments.run_worker", solver_disabled)
        monkeypatch.setattr("polyglot.server_rules.run_worker", solver_disabled)
        monkeypatch.setattr("polyglot.predict.solve", solver_disabled)
        monkeypatch.setattr("polyglot.predict.build_matcher", solver_disabled)

    async def rehearse():
        # Give every eligible judge choice a full lock, first press and cold boot.
        judge_choices = (25, 19, 27, 23, 20, 26, 22, 24, 19, 25)
        for run, choice in enumerate(judge_choices, start=1):
            await stage(tmp_path / f"run-{run}", prediction, seed=run, judge_temperature=choice)
    asyncio.run(rehearse())
