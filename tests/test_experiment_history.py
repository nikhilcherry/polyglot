"""An earlier attempt stays visible when the operator starts a different experiment."""
import asyncio

from aiohttp.test_utils import TestClient, TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock


def test_previous_attempt_is_readable_without_selecting_it_as_live(tmp_path):
    async def run():
        hub = SimHub(clock=SimClock(manual=True))
        pg = Polyglot(hub, tmp_path)
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            e = pg.experiments
            first = (await e.start())["id"]
            for t in [18, 21, 28]:
                for _ in range(2):
                    request = await e.request(t)
                    hub.clock.advance(1000)
                    await hub.press_temperature(t)
                    await pg.ordered("list")
                    hub.clock.advance(700)
                    await e.confirm(request["request_id"], request["seq"], t)
            lock = await e.lock(25)
            await e.arm()
            hub.clock.advance(1000)
            await hub.press_temperature(24)
            await pg.ordered("list")
            hub.clock.advance(700)
            await e.close_attempt()
            await e.stop()
            await pg.rules.reset()
            second = (await e.start())["id"]
            index = await (await client.get("/api/history")).json()
            assert index["simulated"] and {row["id"]: row["attempt_count"] for row in index["experiments"]} == {
                first: 1, second: 0,
            }
            path = "/api/history/" + first
            saved = (await (await client.get(path)).json())["experiment"]
            assert len(saved["heard"]) == 7 and saved["locks"][0]["lock_hash"] == lock["lock_hash"]
            assert saved["attempts"][lock["lock_hash"]][0]["result"] == "MISMATCH"
            assert (await client.get(path, headers={"X-Polyglot-Client": "mcp"})).status == 403
            assert (await client.get("/api/history/" + "0" * 32)).status == 404
            assert pg.snapshot()["experiment"]["id"] == second
    asyncio.run(run())
