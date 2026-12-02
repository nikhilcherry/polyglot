"""Run a credential-free Claude inventory before admitting any stage sentence."""
import asyncio
from contextlib import asynccontextmanager
from datetime import datetime
import json
import os
from pathlib import Path
import shutil
import signal
import sys
import tempfile

from aiohttp import web
from fastmcp import Client
from fastmcp.client.transports import StdioTransport
from polyglot.mcp_server import ROUTES, origin

root = Path(__file__).resolve().parents[1]
names = set("""list_signals learn_signal experiment_start experiment_request_capture experiment_status
             experiment_solve prediction_lock prediction_status propose_rule rule_status delete_rule
             recent_activity send_signal ac_status""".split())
expected = {"mcp__polyglot__" + name for name in names}
bootstrap = ("import sys; sys.path.insert(0,sys.argv[1]); "
             "from polyglot.mcp_server import main; main()")
env_command = shutil.which("env", path=os.defpath)
if not env_command:
    sys.exit("Missing env executable for isolated MCP startup.")
server_args = ["-i", "PATH=" + os.defpath, "POLYGLOT_URL=" + origin(), sys.executable,
               "-I", "-c", bootstrap, str(root)]


CATALOG = {"claude", "Explore", "general-purpose", "Plan", "statusline-setup"}
SUPPORTED_VERSIONS = {"2.1.332 (Claude Code)", "2.1.333 (Claude Code)"}
# These control-protocol features appear in the pinned CLI handshake. The
# pre-prompt model context and outbound schema independently enumerate model tools.
HOST_CAPABILITIES = set("""interrupt_receipt_v1 interrupt_cancel_queued_v1 interrupt_send_now_v1
    interrupt_requeue_taken_v1 msg_lifecycle_v1 request_marker_lists_v1 ask_user_question_unanswered_v1
    lifecycle_wakeup_source_v1 sdk_mcp_tools_list_changed sdk_mcp_manifests mcp_read_resource_v1
    mcp_tool_ui_meta_v1 ui_surface_v1 mcp_call_result_not_for_model_v1 mcp_call_soft_error_result_v1
    mcp_call_check_permissions_v1 voice_call_talk_line_v1 withdrawn_files_note_v2 withdrawn_tools_v1
    ui_pane_widget_v1 reload_plugins_refuse_if_busy_v1 get_usage_detached_v1 silent_resend_files_v1""".split())
CATEGORIES = {"system_prompt": ("System prompt", "used"), "mcp_tools": ("MCP tools", "used"),
              "autocompact_buffer": ("Autocompact buffer", "buffer"), "free_space": ("Free space", "free")}
SERVER_CONFIG = {"type": "stdio", "command": env_command, "args": server_args}


def catalog(agents, capabilities):
    if agents and (len(agents) != len(CATALOG) or set(agents) != CATALOG):
        raise ValueError("unexpected agent catalogue")
    if not isinstance(capabilities, list) or set(capabilities) - HOST_CAPABILITIES:
        raise ValueError("unrecognized control protocol")


def inventory(event):
    if event.get("type") != "system" or event.get("subtype") != "init":
        raise ValueError("missing runtime inventory")
    tools = event.get("tools")
    if not isinstance(tools, list) or sorted(tools) != sorted(expected):
        raise ValueError("unexpected runtime tools")
    servers = event.get("mcp_servers")
    server = {"name": "polyglot", "status": "connected"}
    if servers not in ([server], [{**server, "source": "dynamic"}]):
        raise ValueError("unexpected MCP servers")
    for key in ("skills", "plugins", "slash_commands"):
        if event.get(key) != []:
            raise ValueError("unexpected runtime channels")
    for key in ("hooks", "additional_directories"):
        if event.get(key, []) != []:
            raise ValueError("unexpected runtime access")
    agents = event.get("agents")
    if not isinstance(agents, list) or not all(isinstance(item, str) for item in agents):
        raise ValueError("missing agent inventory")

    # The pinned CLI also reports SDK protocol capabilities. They do not appear
    # in the model tool schema.
    text = {"type", "subtype", "cwd", "session_id", "model", "uuid", "permissionMode",
            "apiKeySource", "claude_code_version", "output_style", "fast_mode_state",
            "original_cwd", "fast_mode_disabled_reason", "view_mode"}
    if event.get("claude_code_version") == "2.1.333" and "written_at" in event:
        try:
            datetime.strptime(event["written_at"], "%Y-%m-%dT%H:%M:%S.%fZ")
        except (TypeError, ValueError):
            raise ValueError("unrecognized runtime timestamp") from None
        text.add("written_at")
    flags = {"analytics_disabled", "product_feedback_disabled", "served_by_anthropic", "sandbox_enabled",
             "per_turn_effort_active", "ultrathink_available", "ultrathink_typed_raises"}
    channels = {"tools", "mcp_servers", "agents", "skills", "plugins", "slash_commands", "hooks",
                "additional_directories", "capabilities"}
    if (event.keys() - text - flags - channels or
            any(type(event[k]) is not str for k in event.keys() & text) or
            any(type(event[k]) is not bool for k in event.keys() & flags)):
        raise ValueError("unrecognized runtime metadata")
    catalog(agents, event.get("capabilities", []))
    return sorted(tools)


async def check_local(directory):
    transport = StdioTransport(env_command, server_args, cwd=directory)
    async with Client(transport, timeout=10, init_timeout=10) as client:
        items = await client.list_tools()
        if set(ROUTES) != names or len(items) != len(names) or {item.name for item in items} != names:
            raise ValueError("stdio tool inventory")
        if await client.list_resources() or await client.list_resource_templates() or await client.list_prompts():
            raise ValueError("unexpected MCP resources or prompts")
        health = await client.call_tool("list_signals", {})
        if health.data["ok"] is not True or health.data["source"] not in {"SIMULATED", "HARDWARE"}:
            raise ValueError("daemon unavailable")
        print("Polyglot stdio and local daemon verified (" + health.data["source"] + ").", flush=True)
        return {"mcp__polyglot__" + item.name: item.input_schema for item in items}


async def probe_output(argv, directory, env):
    probe = await asyncio.create_subprocess_exec(*argv, cwd=directory, env=env,
            stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
    try:
        async with asyncio.timeout(8):
            await probe.stdout.readexactly(131073)
            raise ValueError("CLI preflight output too large")
    except asyncio.IncompleteReadError as eof:
        out = eof.partial
        await asyncio.wait_for(probe.wait(), 2)
    finally:
        if probe.returncode is None:
            probe.kill()
            await probe.wait()
    if probe.returncode:
        raise ValueError("CLI preflight unavailable")
    return out


@asynccontextmanager
async def session(argv, directory, env):
    proc = await asyncio.create_subprocess_exec(*argv, cwd=directory, env=env, start_new_session=True,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.DEVNULL, limit=2**18)
    try:
        yield proc
    finally:
        if proc.stdin:
            proc.stdin.close()
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        while await proc.stdout.read(65536):
            pass
        await proc.wait()


async def send(proc, message):
    proc.stdin.write(json.dumps(message).encode() + b"\n")
    await proc.stdin.drain()


async def receive(proc):
    line = await proc.stdout.readline()
    if not line:
        raise ValueError("CLI closed before verification")
    return json.loads(line)


async def control(proc, subtype, **params):
    await send(proc, {"type": "control_request", "request_id": subtype, "request": {"subtype": subtype, **params}})
    event = await receive(proc)
    response = event.get("response", {})
    if (event.get("type") != "control_response" or response.get("subtype") != "success" or
            response.get("request_id") != subtype or not isinstance(response.get("response"), dict)):
        raise ValueError("unexpected CLI control response")
    return response["response"]


def check_context(data):
    fields = set("""agents apiUsage autoCompactThreshold autocompactSource categories gridRows
        isAutoCompactEnabled maxTokens mcpInstructions mcpTools memoryFiles messageBreakdown model
        percentage rawMaxTokens totalTokens""".split())
    if (data.keys() - fields or any(data.get(k) != [] for k in ("agents", "memoryFiles", "mcpInstructions"))
            or data.get("apiUsage") is not None):
        raise ValueError("unexpected model context")
    categories = data["categories"]
    if len(categories) != len(CATEGORIES) or {c["id"]: (c["name"], c["kind"]) for c in categories} != CATEGORIES:
        raise ValueError("unexpected model context category")
    entries = data["mcpTools"]
    if sorted(t["name"] for t in entries) != sorted(expected) or any(
            set(t) != {"name", "serverName", "tokens", "isLoaded"} or t["serverName"] != "polyglot"
            or type(t["isLoaded"]) is not bool for t in entries):
        raise ValueError("unexpected model context tools")
    # Claude reports isLoaded=false even with tool search disabled. Verify the
    # eager schemas separately on the wire. Every initial message counter is zero.
    breakdown = data["messageBreakdown"]
    if (any(breakdown.get(k) != [] for k in ("toolCallsByType", "attachmentsByType"))
            or any(v != 0 for k, v in breakdown.items() if k not in {"toolCallsByType", "attachmentsByType"})):
        raise ValueError("pre-existing messages or attachments")


async def pre_prompt(proc):
    sdk = await control(proc, "initialize")
    fields = set("""account agents analytics_disabled available_output_styles capabilities claude_code_version
        commands current_permission_mode fast_mode_disabled_reason fast_mode_state feedback_mode
        hook_on_failure_supported hooks_when_unanswered_kept ide_rc_auto_enable_gate models
        other_hook_ask_outranks_host output_style pid remote_control_auto_connect_default
        remote_control_auto_enable remote_control_auto_on_by_default remote_control_available
        sandbox_enabled session_state user_output_styles_dir""".split())
    if (sdk.keys() - fields or sdk.get("commands") != [] or not isinstance(sdk.get("agents"), list)
            or any(not {"name", "description"} <= set(agent) <= {"name", "description", "model"}
                   for agent in sdk["agents"])):
        raise ValueError("unexpected commands or agent definitions")
    catalog([agent["name"] for agent in sdk["agents"]], sdk.get("capabilities", []))
    while True:
        status = await control(proc, "mcp_status")
        servers = status.get("mcpServers")
        if not isinstance(servers, list) or len(servers) != 1:
            raise ValueError("unexpected MCP servers")
        server = servers[0]
        if (server.get("name") != "polyglot" or server.get("config") != SERVER_CONFIG
                or server.get("source") != "dynamic" or server.get("scope") != "dynamic"
                or server.get("transport") != "stdio"):
            raise ValueError("unexpected MCP configuration")
        if server.get("status") == "pending":
            await asyncio.sleep(0.2)
            continue
        if server.get("status") != "connected" or sorted(t["name"] for t in server["tools"]) != sorted(names):
            raise ValueError("unexpected connected tools")
        break
    check_context(await control(proc, "get_context_usage", detail="summary"))


async def local_inventory(argv, directory, env, schemas):
    # The endpoint has no model, provider credentials, inference, or forwarding.
    # Compare each request in memory, rejecting the whole probe on any differing retry.
    received = False
    matched = True
    startup_complete = False

    async def reject(request):
        nonlocal received, matched
        if not startup_complete:
            matched = False
        if request.method == "POST" and request.path == "/v1/messages":
            received = True
            try:
                body = await request.json()
                items = body["tools"]
                wire_names = [tool["name"] for tool in items]
                if (sorted(wire_names) != sorted(expected) or body.get("mcp_servers") or body.get("container")
                        or any(set(t) != {"name", "description", "input_schema"}
                               or t["input_schema"] != schemas[t["name"]] for t in items)):
                    matched = False
            except (ValueError, KeyError, TypeError, web.HTTPRequestEntityTooLarge):
                matched = False
        return web.json_response({"type": "error", "error": {"type": "invalid_request_error",
                                 "message": "Local inventory check ended."}}, status=400)

    app = web.Application(client_max_size=2**20)
    app.router.add_route("*", "/{path:.*}", reject)
    runner = web.AppRunner(app, access_log=None)
    await runner.setup()
    try:
        await web.TCPSite(runner, "127.0.0.1", 0).start()
        endpoint = "http://127.0.0.1:" + str(runner.addresses[0][1])
        async with session(argv, directory, {**env, "ANTHROPIC_BASE_URL": endpoint,
                                             "ANTHROPIC_API_KEY": "local-inventory-fixture"}) as proc:
            async with asyncio.timeout(25):
                await pre_prompt(proc)
                if not matched:
                    raise ValueError("provider request before pre-prompt verification")
                startup_complete = True
                await send(proc, {"type": "user", "message": {"role": "user", "content": "Inventory fixture."}})
                runtime = inventory(await receive(proc))
                while True:
                    event = await receive(proc)
                    if event.get("type") == "result":
                        break
                    if event.get("type") != "assistant" or not event.get("is_api_error_message"):
                        raise ValueError("unexpected fixture output")
                if not received or not matched:
                    raise ValueError("outbound tool schema differs from runtime")
                return runtime
    finally:
        await runner.cleanup()


async def run(directory, sentence, schemas):
    binary = shutil.which("claude")
    if not binary:
        sys.exit("Claude CLI missing. Inventory UNVERIFIED. Stage launch BLOCKED. Offline parser available. No inference.")
    if sys.platform != "linux" or Path("/etc/claude-code").exists():
        raise ValueError("managed startup unverified")

    env = {"PATH": os.defpath, "HOME": directory, "CLAUDE_CONFIG_DIR": directory,
           "TMPDIR": directory, "LANG": "C.UTF-8", "CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC": "1",
           "DISABLE_AUTOUPDATER": "1", "DISABLE_TELEMETRY": "1", "ENABLE_TOOL_SEARCH": "false"}
    # Ignore inherited credentials, proxies, provider overrides and settings.
    offline = {**env, "ANTHROPIC_BASE_URL": "http://127.0.0.1:1", "HTTP_PROXY": "http://127.0.0.1:1",
               "HTTPS_PROXY": "http://127.0.0.1:1", "NO_PROXY": "127.0.0.1"}
    optional = ("agents-md", "plugin-authoring", "privacy", "telemetry", "verbs")
    settings = {"disableAllHooks": True,
                "enabledPlugins": {"cc-plugin-" + n + "@builtin": False for n in optional}}
    common = ["--bare", "--restricted", "--no-chrome", "--disable-slash-commands", "--setting-sources", "",
              "--strict-mcp-config", "--settings", json.dumps(settings)]
    args = [*common, "--tools", "", "--permission-mode", "dontAsk", "--permission-prompts", "none",
            "--agents", "{}", "--no-session-persistence",
            "--mcp-config", json.dumps({"mcpServers": {"polyglot": SERVER_CONFIG}}),
            "--allowedTools", ",".join(sorted(expected)), "--print", "--verbose",
            "--input-format", "stream-json", "--output-format", "stream-json"]
    for flag, check in (("--version", lambda s: s.strip() in SUPPORTED_VERSIONS),
                        ("--help", lambda s: all(f in s for f in args if f.startswith("--")))):
        output = await probe_output([binary, flag], directory, offline)
        if not check(output.decode()):
            raise ValueError("unknown CLI configuration")
    raw = await probe_output([binary, *common, "plugin", "list", "--json"], directory, offline)
    plugins = json.loads(raw)
    if not isinstance(plugins, list) or any(
            not isinstance(p, dict) or type(p.get("enabled")) is not bool for p in plugins):
        raise ValueError("unrecognized plugin inventory")
    enabled = sum(p["enabled"] for p in plugins)
    if enabled:
        sys.exit(f"Claude inventory UNVERIFIED. CLI reports {enabled} enabled plugin(s). Stage launch BLOCKED.")

    tools = await local_inventory([binary, *args], directory, offline, schemas)
    print("Credential-free loopback inventory. Pre-prompt model context verified. Zero active agents or memory files.")
    print(f"Runtime and outbound request each offered {len(tools)} tools. Zero runtime plugins, skills or slash commands.",
          *tools, sep="\n")
    print(f"All {len(tools)} outbound input schemas matched local stdio. No inference.", flush=True)
    if sentence == "--check":
        return
    if "ANTHROPIC_API_KEY" not in list(os.environ):
        sys.exit("Human launch needs ANTHROPIC_API_KEY. Stage sentence withheld. Offline parser available.")

    # Verify this process's connected server and effective tool context before
    # sending the sentence. Claude emits its full system init after first input.
    live_dir = tempfile.mkdtemp(prefix="session-", dir=directory)
    live_env = {**env, "HOME": live_dir, "TMPDIR": live_dir, "CLAUDE_CONFIG_DIR": live_dir}
    cleared = [arg for key in os.environ if key != "ANTHROPIC_API_KEY" for arg in ("-u", key)]
    isolated = [f"{key}={value}" for key, value in live_env.items()]
    async with session([env_command, *cleared, *isolated, binary, *args], live_dir, None) as proc:
        async with asyncio.timeout(12):
            await pre_prompt(proc)
        await send(proc, {"type": "user", "message": {"role": "user", "content": sentence}})
        proc.stdin.close()
        async with asyncio.timeout(120):
            if inventory(await receive(proc)) != tools:
                raise ValueError("live runtime inventory differs")
            while True:
                event = await receive(proc)
                if event.get("type") == "system" or event.get("type") == "control_request":
                    raise ValueError("session configuration changed")
                if event.get("type") == "result":
                    if event.get("subtype") != "success" or event.get("is_error") is not False:
                        raise ValueError("session failed")
                    print(event["result"])
                    return


async def main():
    if len(sys.argv) != 2 or not 1 <= len(sys.argv[1]) <= 300:
        sys.exit("Usage: scripts/claude-demo.sh --check | 'one stage sentence'")
    with tempfile.TemporaryDirectory(prefix="polyglot-demo-") as directory:
        try:
            schemas = await asyncio.wait_for(check_local(directory), 30)
        except Exception:
            sys.exit("Polyglot unavailable or stdio inventory unexpected. Demo stopped.")
        try:
            await run(directory, sys.argv[1], schemas)
        except Exception:
            sys.exit("Claude session unavailable or effective tool inventory UNVERIFIED. Demo stopped.")


def launch():
    asyncio.run(main())
