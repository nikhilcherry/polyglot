#!/usr/bin/env bash
# One stage sentence per fresh session. --check verifies local stdio and HTTP only.
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
python="$root/.venv-finale/bin/python"
[[ -x "$python" ]] || { echo "Set up .venv-finale using README.md." >&2; exit 1; }
# -I suppresses inherited Python configuration. Keep stdin free of CLI commands.
exec "$python" -I - "$root" "$@" <<'PY'
import asyncio
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

root = Path(sys.argv[1])
sys.path.insert(0, str(root))
from fastmcp import Client
from fastmcp.client.transports import StdioTransport
from polyglot.mcp_server import ROUTES, origin

names = set(ROUTES)
expected = {"mcp__polyglot__" + name for name in names}
bootstrap = ("import sys; sys.path.insert(0,sys.argv[1]); "
             "from polyglot.mcp_server import main; main()")
env_command = shutil.which("env", path=os.defpath)
if not env_command:
    sys.exit("Missing env executable for isolated MCP startup.")
server_args = ["-i", "PATH=" + os.defpath, "POLYGLOT_URL=" + origin(), sys.executable,
               "-I", "-c", bootstrap, str(root)]


def inventory(event):
    if event.get("type") != "system" or event.get("subtype") != "init":
        return False
    channels = {"tools", "mcp_servers", "agents", "skills", "plugins", "slash_commands", "hooks"}
    metadata = {"type", "subtype", "cwd", "session_id", "model", "uuid", "permissionMode",
                "apiKeySource", "claude_code_version", "output_style", "fast_mode_state"}
    if set(event) - channels - metadata or any(type(event[k]) is not str for k in event.keys() & metadata):
        return False
    tools = event.get("tools")
    if not isinstance(tools, list) or len(tools) != len(expected) or set(tools) != expected:
        return False
    servers = event.get("mcp_servers")
    if (not isinstance(servers, list) or len(servers) != 1 or
            servers[0] != {"name": "polyglot", "status": "connected"}):
        return False
    # --bare and --safe-mode both document managed hook exemptions. Absence of
    # an effective hook inventory leaves that capability unverified.
    return all(event.get(key) == [] for key in ("agents", "skills", "plugins", "slash_commands", "hooks"))


async def check_local(directory):
    transport = StdioTransport(env_command, server_args, cwd=directory)
    async with Client(transport, timeout=10, init_timeout=10) as client:
        items = await client.list_tools()
        if len(items) != len(names) or {item.name for item in items} != names:
            raise ValueError("stdio tool inventory")
        if await client.list_resources() or await client.list_resource_templates() or await client.list_prompts():
            raise ValueError("unexpected MCP resources or prompts")
        health = await client.call_tool("list_signals", {})
        if health.data["ok"] is not True or health.data["source"] not in {"SIMULATED", "HARDWARE"}:
            raise ValueError("daemon unavailable")
        print("Polyglot stdio and local daemon verified (" + health.data["source"] + ").", flush=True)


async def run(directory, sentence):
    binary = shutil.which("claude")
    if not binary:
        raise ValueError("Claude CLI missing")
    # Keep Python, plugin, provider URL, permission and SDK environment overrides
    # out of the Claude process. Auth is inherited only at human launch time.
    env = {"PATH": os.defpath, "HOME": directory, "CLAUDE_CONFIG_DIR": directory,
           "TMPDIR": directory, "LANG": "C.UTF-8"}
    args = ["--bare", "--restricted", "--safe-mode", "--tools", "", "--no-chrome",
            "--disable-slash-commands", "--setting-sources", "", "--strict-mcp-config",
            "--permission-mode", "dontAsk", "--permission-prompts", "none", "--agents", "{}",
            "--settings", '{"disableAllHooks":true,"enabledPlugins":{}}', "--no-session-persistence",
            "--mcp-config", json.dumps({"mcpServers": {"polyglot": {"type": "stdio",
                                      "command": env_command, "args": server_args}}}),
            "--allowedTools", ",".join(sorted(expected)), "--print", "--verbose",
            "--input-format", "stream-json", "--output-format", "stream-json"]
    for flag, check in (("--version", lambda s: s.strip() == "2.1.332 (Claude Code)"),
                        ("--help", lambda s: all(f in s for f in args if f.startswith("--")))):
        probe = await asyncio.create_subprocess_exec(binary, flag, cwd=directory, env=env,
                        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
        try:
            output, _ = await asyncio.wait_for(probe.communicate(), 8)
        finally:
            if probe.returncode is None:
                probe.kill()
                await probe.wait()
        if probe.returncode or not check(output.decode()):
            raise ValueError("unknown CLI configuration")
    help_text = " ".join(output.decode().lower().split())
    if ("hooks of managed plugins still apply" in help_text
            or "hooks of your organization's managed plugins are unaffected" in help_text):
        # Managed startup hooks may execute before the inventory message. A
        # post-start inventory cannot undo that side effect.
        sys.exit("Claude inventory UNVERIFIED. This CLI permits managed startup hooks. No session started.")
    # A missing or reworded exemption is not evidence that startup is isolated.
    # The audited real CLI has no such guarantee. The local test shim can
    # explicitly attest to running no hooks before its inventory handshake.
    if "all startup hooks, including managed hooks, are disabled" not in help_text:
        raise ValueError("no pre-session hook isolation guarantee")
    if sys.platform != "linux" or Path("/etc/claude-code").exists():
        raise ValueError("managed configuration requires independent review")
    # Leave credential values to the installed CLI. The MCP child starts with
    # an empty environment, and no credential is recorded in argv or config.
    cleared = [arg for key in os.environ if key != "ANTHROPIC_API_KEY" for arg in ("-u", key)]
    isolated = [f"{key}={value}" for key, value in env.items()]
    proc = await asyncio.create_subprocess_exec(env_command, *cleared, *isolated, binary, *args, cwd=directory,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.DEVNULL, limit=2**20)
    try:
        async def send(obj):
            proc.stdin.write(json.dumps(obj).encode() + b"\n")
            await proc.stdin.drain()
        # Only the SDK initialization handshake is permitted before verification.
        await send({"type": "control_request", "request_id": "polyglot-init",
                    "request": {"subtype": "initialize"}})
        async with asyncio.timeout(12):
            while True:
                line = await proc.stdout.readline()
                if not line:
                    raise ValueError("CLI closed before startup inventory")
                event = json.loads(line)
                if event.get("type") == "control_response":
                    continue
                if not inventory(event):
                    raise ValueError("startup inventory incomplete or unexpected")
                break
        await send({"type": "user", "message": {"role": "user", "content": sentence}})
        proc.stdin.close()
        async with asyncio.timeout(120):
            while line := await proc.stdout.readline():
                event = json.loads(line)
                if event.get("type") == "system" and not inventory(event):
                    raise ValueError("session configuration changed")
                if event.get("type") == "result":
                    if event.get("subtype") != "success" or event.get("is_error") is not False:
                        raise ValueError("session failed")
                    print(event["result"])
                    return
            raise ValueError("no final result")
    finally:
        if proc.returncode is None:
            proc.kill()
        await proc.wait()


async def main():
    if len(sys.argv) != 3 or not 1 <= len(sys.argv[2]) <= 300:
        sys.exit("Usage: scripts/claude-demo.sh --check | 'one stage sentence'")
    with tempfile.TemporaryDirectory(prefix="polyglot-demo-") as directory:
        try:
            await asyncio.wait_for(check_local(directory), 30)
        except Exception:
            sys.exit("Polyglot unavailable or stdio inventory unexpected. Demo stopped.")
        if sys.argv[2] == "--check":
            print("Live Claude inventory UNVERIFIED. No model session started.")
            return
        try:
            await run(directory, sys.argv[2])
        except Exception:
            sys.exit("Claude session unavailable or effective tool inventory UNVERIFIED. Demo stopped.")


asyncio.run(main())
PY
