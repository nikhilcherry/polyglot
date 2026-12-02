"""Passive Coolix readback and the receive-only command surface."""
import asyncio
from pathlib import Path
import subprocess

from aiohttp.test_utils import TestClient, TestServer
import pytest

from polyglot import ac, protocol
from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub

ROOT = Path(__file__).resolve().parents[1]


def test_recorded_firmware_frame_and_host_label(tmp_path):
    binary = tmp_path / "check"
    src = ROOT / "firmware/node/src"
    subprocess.run(["g++", "-std=gnu++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    f"-I{src}", str(ROOT / "tests/ac_native/check.cpp"), str(src / "polyglot/ac_ir.cpp"),
                    "-o", str(binary)], check=True, timeout=120)
    seen = subprocess.check_output([binary], text=True, timeout=30).strip()
    assert seen == "0xB2BF40"
    assert ac.describe(seen) == {"state": seen, "power": "cool", "temperature": 24}
    assert ac.describe("0xB27BE0")["power"] == "off"
    assert ac.describe("0xB20FE0")["power"] == "other"
    assert ac.describe(None) is None


def test_ac_observation_is_read_only(tmp_path):
    with pytest.raises(protocol.ProtocolError):
        protocol.encode_request("ac_send", 1, "a" * 32, setting=24)

    async def run():
        hub = SimHub()
        pg = Polyglot(hub, tmp_path)
        async with TestClient(TestServer(make_app(pg), host="127.0.0.1")) as client:
            mcp = {"X-Polyglot-Client": "mcp"}
            human = {"Origin": str(client.make_url("/")).rstrip("/"), "X-Polyglot-Human": pg.human_token}
            async with pg.mutation, asyncio.timeout(2):
                reply = await (await client.get("/api/ac", headers=mcp)).json()
            assert reply["ok"] and reply["ac"] == {"last_seen": None, "captures": 0, "last_timing_count": 0}
            assert "repeat" not in reply
            before = len(hub.sent_lines)
            for path in ("send", "repeat", "stop"):
                for headers in (mcp, human):
                    r = await client.post("/api/ac/" + path, json={"power": "off"}, headers=headers)
                    assert r.status in {403, 404}
            assert len(hub.sent_lines) == before

    asyncio.run(run())
