"""Verify the demo launcher's local MCP inventory against the running finale daemon."""
import asyncio
import os
from pathlib import Path

from aiohttp.test_utils import TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub


def test_installed_launcher_checks_real_polyglot_without_a_model(tmp_path):
    async def run():
        root = Path(__file__).resolve().parents[1]
        app = make_app(Polyglot(SimHub(), tmp_path / "simulated"))
        async with TestServer(app, host="127.0.0.1") as server:
            env = {**os.environ, "POLYGLOT_URL": str(server.make_url("/")).rstrip("/")}
            process = await asyncio.create_subprocess_exec(
                root / "scripts/claude-demo.sh", "--check", cwd=root, env=env,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
            )
            output, _ = await asyncio.wait_for(process.communicate(), 45)
            assert process.returncode == 0
            assert b"Polyglot stdio and local daemon verified (SIMULATED)" in output
            assert b"No model session started" in output
    asyncio.run(run())
