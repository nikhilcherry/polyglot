import asyncio
import json

from aiohttp.test_utils import TestClient, TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock


def test_loopback_role_boundaries_and_end_to_end_exact(tmp_path):
    async def go():
        pg = Polyglot(SimHub(clock=SimClock(manual=True)), tmp_path)
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            origin = str(client.make_url("/")).rstrip("/")
            page = await client.get("/")
            assert pg.human_token in await page.text()
            assert page.headers["X-Frame-Options"] == "DENY"
            assert page.headers["Cache-Control"] == "no-store"
            human = {"Origin": origin, "X-Polyglot-Human": pg.human_token}
            mcp = {"X-Polyglot-Client": "mcp"}

            async def post(path, data, headers):
                response = await client.post(path, json=data, headers=headers)
                return response.status, await response.json()

            for headers in [
                {},
                mcp,
                {"Origin": origin},
                {**human, "Origin": "null"},
                {**human, "Host": "localhost"},
                {**human, "Origin": "http://example.invalid"},
                {**mcp, "Origin": origin},
            ]:
                status, result = await post("/api/reset", {}, headers)
                assert status == 403 and result["source"] == "SIMULATED"
                assert pg.human_token not in json.dumps(result)
            assert (await client.get("/", headers=mcp)).status == 403
            assert (await client.get("/api/state", headers={"Host": "127.0.0.1:1"})).status == 403
            for content in [
                b'{"name":"a","name":"b"}',
                b'{"name":0.3}',
                b'{"name":"' + b"a" * 2048 + b'"}',
            ]:
                resp = await client.post(
                    "/api/learn", data=content, headers={**mcp, "Content-Type": "application/json"}
                )
                assert resp.status == 400 and (await resp.json())["error"] == "bad_request"
            assert (await client.post("/api/learn", data={"name": "bell"}, headers=mcp)).status == 400
            assert (await post("/api/send", {"name": "call_button"}, mcp))[0] == 400
            assert (await post("/api/learn", {"name": "call_button", "code": {}}, mcp))[0] == 400
            assert (await post("/api/learn", {"name": "call_button"}, mcp))[0] == 200
            for _ in range(2):
                pg.hub.clock.advance(1000)
                assert (await post("/api/sim/press", {"button": "call_button"}, human))[0] == 200
            draft = (
                await post("/api/rules/propose", {"trigger": "call_button", "action": "amma_light_on"}, mcp)
            )[1]["draft"]
            path = "/api/drafts/" + draft["id"] + "/approve"
            assert (await post(path, {}, mcp))[0] == 403
            assert (await post(path, {}, human))[1]["draft"]["status"] == "active"
            state = await (await client.get("/api/state")).json()
            assert state["source"] == "SIMULATED" and state["simulated"] is True
            assert pg.human_token not in json.dumps(state)
            ws = await client.ws_connect("/ws", headers={"Origin": origin})
            assert await ws.receive_json() == state
            await ws.close()
            assert (await client.get("/ws", headers={"Origin": "null"})).status == 403
            reply = await (await client.get("/api/rules", params={"id": draft["id"]}, headers=mcp)).json()
            assert [r["id"] for r in reply["rules"]] == [1]
            assert (await post("/api/reset", {}, human))[1]["reset"] == "confirmed"

    asyncio.run(go())


def test_shutdown_with_dashboard_stream_open(tmp_path):
    async def run():
        pg = Polyglot(SimHub(), tmp_path)
        server = TestServer(make_app(pg), host="127.0.0.1")
        async with TestClient(server) as client:
            origin = str(client.make_url("/")).rstrip("/")
            async with client.ws_connect("/ws", headers={"Origin": origin}) as socket:
                await socket.receive_json()
                async with asyncio.timeout(2):
                    await asyncio.gather(socket.receive(), server.close())
                assert socket.closed and not pg.listeners

    asyncio.run(run())
