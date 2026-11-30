"""Verify the demo launcher's local MCP inventory against the running finale daemon."""
import asyncio
import os
import shutil
from pathlib import Path

import pytest
from aiohttp.test_utils import TestServer

from polyglot.mcp_server import ROUTES
from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub


def test_installed_launcher_checks_real_polyglot_without_a_model(tmp_path):
    async def run():
        root = Path(__file__).resolve().parents[1]
        app = make_app(Polyglot(SimHub(), tmp_path / "simulated"))
        async with TestServer(app, host="127.0.0.1") as server:
            env = {"PATH": os.environ["PATH"], "POLYGLOT_URL": str(server.make_url("/")).rstrip("/")}
            process = await asyncio.create_subprocess_exec(
                root / "scripts/claude-demo.sh", "--check", cwd=root, env=env,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
            )
            stdout, stderr = await asyncio.wait_for(process.communicate(), 45)
            output = stdout + stderr
            assert b"Polyglot stdio and local daemon verified (SIMULATED)" in output
            assert b"Credential-free loopback inventory" in output
            assert process.returncode == 0, output.decode()
            assert b"Runtime and outbound request each offered 13 tools" in output
            listed = [line.decode() for line in output.splitlines() if line.startswith(b"mcp__")]
            assert listed == sorted("mcp__polyglot__" + name for name in ROUTES)
            assert b"Pre-prompt model context verified. Zero active agents or memory files." in output
            assert b"No inference" in output
    asyncio.run(run())


def test_missing_claude_fails_required_inventory_check(tmp_path, monkeypatch):
    from polyglot import claude_demo

    monkeypatch.setattr(shutil, "which", lambda _: None)
    with pytest.raises(SystemExit, match="Claude CLI missing.*Offline parser available"):
        asyncio.run(claude_demo.run(str(tmp_path), "--check", {}))
