"""Exercise the public stdio transport against an instrumented loopback daemon."""
import asyncio
from contextlib import asynccontextmanager
import json
import os
from pathlib import Path
import shutil
import sys

from aiohttp import web
from aiohttp.test_utils import TestServer
from fastmcp import Client
from fastmcp.client.transports import StdioTransport
import pytest

from polyglot import claude_demo, mcp_server as api, nlrule, safety

ROOT = Path(__file__).resolve().parents[1]
DRAFT = "c" * 32
LOCK = "d" * 64
REQUEST_ID = "0000000100000001"
SENSITIVE = "private-response-fixture"
ENVELOPE = {"ok": True, "source": "SIMULATED", "simulated": True}
SIGNAL = {"name": "call_button", "status": "learned", "captures": 2, "code": SENSITIVE}
EXP = {"id": DRAFT, "status": "running", "lock": None, "locks": [], "solution": None, "attempts": {},
       "taught": [], "request": None, "stopped": False, "training_frozen": False, "raw": SENSITIVE}
RULE = {"id": DRAFT, "status": "pending", "outcome": None, "trigger": "call_button", "action": "amma_light_on",
        "source": "MCP", "readback": "When call button is pressed, turn the light on.", "matcher": SENSITIVE}
AC_CODE = {"state": "0xB2BF40", "power": "cool", "temperature": 24}
AC = {"last_seen": AC_CODE, "captures": 1, "last_timing_count": 199, "raw": SENSITIVE}
TEST_CASES = [
    ("list_signals", "GET", "/api/signals", {}, {"signals": [SIGNAL]}),
    ("learn_signal", "POST", "/api/learn", {"name": "call_button"}, {"learning": SIGNAL}),
    ("experiment_start", "POST", "/api/experiment/start", {}, {"experiment": EXP}),
    ("experiment_request_capture", "POST", "/api/experiment/capture", {"temperature": 18},
     {"request": {"temperature": 18, "seq": None, "status": "waiting", "timings": SENSITIVE}}),
    ("experiment_status", "GET", "/api/experiment", {}, {"experiment": EXP}),
    ("experiment_solve", "POST", "/api/experiment/solve", {"temperature": 25},
     {"solution": {"status": "ABSTAIN", "temperature": 25, "next_temperature": 22, "reason": SENSITIVE}}),
    ("prediction_lock", "POST", "/api/prediction/lock", {"temperature": 25},
     {"lock": {"temperature": 25, "seq": 6, "lock_hash": LOCK, "profile": SENSITIVE}}),
    ("prediction_status", "GET", "/api/prediction", {}, {"prediction": EXP}),
    ("propose_rule", "POST", "/api/rules/propose", {"trigger": "call_button", "action": "amma_light_on"},
     {"draft": RULE}),
    ("rule_status", "GET", "/api/rules", {"id": DRAFT}, {"drafts": [RULE], "rules": [], "drift": ["reset_outcome_unknown", "matchers_slot_33_changed", SENSITIVE]}),
    ("delete_rule", "POST", "/api/rules/delete", {"id": 1}, {"rule": {**RULE, "status": "deleted"}}),
    ("recent_activity", "GET", "/api/activity", {}, {"activity": [
        {"utc": "2026-11-01T12:00:00+00:00", "kind": "rx", "source": "SIMULATED", "code": SENSITIVE}]}),
    ("send_signal", "POST", "/api/send", {"name": "amma_light_on"}, {"request_id": REQUEST_ID}),
    ("ac_status", "GET", "/api/ac", {}, {"ac": AC}),
]


@asynccontextmanager
async def local_http(handler):
    app = web.Application()
    app.router.add_route("*", "/{path:.*}", handler)
    async with TestServer(app, host="127.0.0.1") as server:
        yield str(server.make_url("/")).rstrip("/")


def transport(url):
    return StdioTransport(sys.executable, ["-m", "polyglot.mcp_server"], cwd=str(ROOT),
                          env={"POLYGLOT_URL": url})


def test_full_stdio_inventory_and_route_mapping():
    async def go():
        calls = []
        expected = {}

        async def handler(req):
            args = dict(req.query) if req.method == "GET" else await req.json()
            calls.append((req.method, req.path, args))
            assert req.headers.get("X-Polyglot-Client") == "mcp"
            assert not {"Origin", "X-Polyglot-Human", "Authorization", "Cookie"}.intersection(req.headers)
            return web.json_response({**ENVELOPE, "token": SENSITIVE, **expected})

        async with local_http(handler) as url, Client(transport(url)) as client:
            advertised = await client.list_tools()
            assert sorted(t.name for t in advertised) == sorted(row[0] for row in TEST_CASES)
            assert not await client.list_resources() and not await client.list_resource_templates()
            assert not await client.list_prompts()
            for name, method, path, args, envelope in TEST_CASES:
                expected.clear()
                expected.update(envelope)
                result = await client.call_tool(name, args)
                assert (method, path, args) == calls[-1]
                assert not result.is_error and result.data["source"] == "SIMULATED"
                assert set(result.data) == set(ENVELOPE) | set(envelope)
                assert SENSITIVE not in str(result)
                if name == "rule_status":
                    assert result.data["drift"] == ["reset_outcome_unknown", "matchers_slot_33_changed", "unrecognized_inventory_difference"]
            for bounds in ({"below": 24}, {"min": 18, "max": 23}):
                expected.clear()
                expected.update(draft={**{k: v for k, v in RULE.items() if k != "trigger"},
                    "range": {"min": 18, "max": 23}, "readback": "Turn the light on for 18–23°C, "
                    "using the AC settings you taught. Temperatures below 18 aren't covered."})
                args = {"range": bounds, "action": "amma_light_on"}
                result = await client.call_tool("propose_rule", args)
                assert result.data["draft"]["readback"] == expected["draft"]["readback"]
                assert calls[-1] == ("POST", "/api/rules/propose", args)
            total = len(calls)
            for name, args in (
                ("propose_rule", {"action": "amma_light_on"}),
                ("propose_rule", {"action": "amma_light_on", "trigger": "bell", "range": {"below": 24}}),
                ("propose_rule", {"action": "amma_light_off", "range": {"min": 1, "max": 17}}),
                ("propose_rule", {"action": "amma_light_off", "range": {"below": 20, "raw": []}}),
                ("propose_rule", {"action": "amma_light_off", "range": {"below": True}}),
                ("propose_rule", {"action": "amma_light_on", "trigger": "amma_light_off"}),
                ("send_signal", {"name": "call_button"}), ("send_signal", {"name": "amma_light_on", "raw": []}),
                ("ac_send", {"power": "cool", "temperature": 24}),
                ("ac_repeat", {"power": "off", "seconds": 60}), ("ac_stop", {}),
                ("learn_signal", {"name": "amma_light_on"}), ("learn_signal", {"name": "../button"}),
                ("learn_signal", {"name": "button", "kind": "action"}), ("delete_rule", {"id": True}),
                ("delete_rule", {"id": "1"}), ("rule_status", {"id": "../page"}),
                ("experiment_solve", {"temperature": "25"}), ("experiment_request_capture", {"temperature": 1.5}),
                ("experiment_start", {"temperature": 20}), ("approve_rule", {"id": DRAFT}),
                ("prediction_check", {}), ("raw", {"timings": []}), ("read_file", {"path": "."}),
                ("Agent", {}), ("Task", {}), ("Skill", {}), ("Bash", {}), ("Read", {}),
                ("Write", {}), ("Edit", {}), ("WebFetch", {}), ("WebSearch", {}),
            ):
                error = await client.call_tool(name, args, raise_on_error=False)
                assert error.is_error, (name, args, error)
            assert len(calls) == total
    asyncio.run(go())


@pytest.mark.parametrize(("reason", "public"), [
    ("25°C was already taught.", "Choose an untaught temperature. This temperature was already taught."),
    ("The taught temperature range is too wide.", "The taught temperature range is too wide."),
    ("Two temperatures sent the same signal, so check the labels.",
     "Two temperatures sent the same signal, so check the labels."),
    (f"25°C was already taught. {SENSITIVE}", None),
    ("26°C was already taught.", None),
])
def test_abstention_reason_through_http_projection(monkeypatch, reason, public):
    async def go():
        solution = {"status": "ABSTAIN", "temperature": 25, "reason": reason, "next_temperature": None}

        async def handler(req):
            return web.json_response({**ENVELOPE, "solution": solution})

        async with local_http(handler) as url:
            monkeypatch.setenv("POLYGLOT_URL", url)
            result = await api._call("experiment_solve", temperature=25)
            assert result["solution"]["reason"] == (public or
                "The solver abstained. Review the training captures and the reason on the page.")
    asyncio.run(go())


def test_stopped_without_press_through_status_projections(monkeypatch):
    async def go():
        attempt = {"status": "cancelled", "seq": None, "result": None,
                   "reason": "stopped_before_first_press"}
        exp = {**EXP, "status": "stopped", "stopped": True,
               "attempts": {LOCK: [{**attempt, "raw": SENSITIVE}]}}

        async def handler(req):
            field = "experiment" if req.path == "/api/experiment" else "prediction"
            return web.json_response({**ENVELOPE, field: exp})

        async with local_http(handler) as url:
            monkeypatch.setenv("POLYGLOT_URL", url)
            for field in ("experiment", "prediction"):
                result = await api._call(field + "_status")
                assert result[field]["attempts"][LOCK] == [attempt]
    asyncio.run(go())


def test_fail_closed_on_invalid_daemon_response(monkeypatch):
    async def go():
        reply = {}
        seen = []

        async def handler(req):
            seen.append(req.path)
            if reply.get("redirect"):
                raise web.HTTPFound("/")
            return web.json_response(reply["body"], status=reply.get("status", 200))

        async with local_http(handler) as url:
            monkeypatch.setenv("POLYGLOT_URL", url)
            for item, message in [
                ({"body": {**ENVELOPE, "error": SENSITIVE, "ok": False}, "status": 409}, "request_refused"),
                ({"body": {**ENVELOPE, "error": "busy", "ok": False}, "status": 409}, "busy"),
                ({"body": {**ENVELOPE, "experiment": EXP}}, "Unexpected"),
                ({"body": {**ENVELOPE, "signals": [], "source": "HARDWARE"}}, "Unexpected"),
                ({"body": {**ENVELOPE, "signals": [{"name": "bell", "status": {"token": SENSITIVE}}]}}, "Unexpected"),
                ({"redirect": True}, "Unexpected"),
            ]:
                reply.clear()
                reply.update(item)
                with pytest.raises(api.ToolError, match=message) as error:
                    await api._call("list_signals")
                assert SENSITIVE not in str(error.value)
            assert set(seen) == {"/api/signals"}
    asyncio.run(go())


@pytest.mark.parametrize("origin", ["http://localhost:8770", "http://127.0.0.1:8770/",
                                     "http://127.0.0.1:8770@localhost", "https://127.0.0.1:8770",
                                     "http://127.0.0.1:99999", "http://127.0.0.1:8770?x=1",
                                     "http://192.0.2.1:8770", "file:///tmp/test"])
def test_origin_is_exact_loopback(monkeypatch, origin):
    monkeypatch.setenv("POLYGLOT_URL", origin)
    with pytest.raises(api.ToolError):
        api.origin()


def test_stage_sentences_and_exact_canonical_bounds():
    assert nlrule.SOURCE == "Offline parser, no AI"
    assert nlrule.parse("If Amma sets the AC below 24, turn on my light", []) == {
        "range": {"below": 24}, "action": "amma_light_on"}
    assert nlrule.parse("When the call button is pressed, turn on Amma's light", ["call_button"]) == {
        "trigger": "call_button", "action": "amma_light_on"}
    assert nlrule.parse("If Amma sets the AC between 18 and 23°C, turn off my light.", []) == {
        "range": {"min": 18, "max": 23}, "action": "amma_light_off"}


@pytest.mark.parametrize("sentence", [
    "When the call button is pressed, turn on Amma's light",  # untaught
    "When the amma light off is pressed, turn on my light",
    "If Amma sets the AC below 24, turn on my light and open the door",
    "If Amma sets the AC below 24, turn on someone else's light",
    "If Amma sets the AC below 24.5, turn on my light",
    "If Amma sets the AC between 24 and 18, turn on my light",
    "If Amma sets the AC below 99999, turn on my light",
])
def test_no_partial_offline_matches(sentence):
    with pytest.raises(ValueError):
        nlrule.parse(sentence, ["amma_light_off"])


def test_capture_messages_and_reserved_names():
    code = {"proto": "NEC", "bits": 32, "value": "0x00000001"}
    assert safety.judge_captures(code, code).code == code
    assert "differ" in safety.judge_captures(code, {**code, "value": "0x00000002"}).reason
    assert "Unsupported" in safety.judge_captures(code, {**code, "bits": 19}).reason
    for name in ("amma_light_on", "amma_light_off"):
        with pytest.raises(ValueError, match="reserved"):
            safety.trigger_name(name)


def test_launcher_verifies_before_any_user_prompt(tmp_path):
    # Fake only Claude. The launcher checks its wire schema over actual loopback HTTP.
    project = tmp_path / "fixture"
    (project / "scripts").mkdir(parents=True)
    script = project / "scripts/claude-demo.sh"
    shutil.copy(ROOT / "scripts/claude-demo.sh", script)
    (project / ".venv-finale").symlink_to(Path(sys.executable).parent.parent)
    (project / "polyglot").symlink_to(ROOT / "polyglot")
    binary = tmp_path / "bin"
    binary.mkdir()
    fixture = tmp_path / "startup"
    observed = tmp_path / "observed"
    live_payload = tmp_path / "live-init"
    managed = tmp_path / "enabled-plugin"
    started = tmp_path / "started"
    fake = binary / "claude"
    fake.write_text("#!" + sys.executable + "\n" + r'''
import json, os, sys, urllib.request, urllib.error
from pathlib import Path
cfg, seen = Path(FIXTURE), Path(OBSERVED)
if "--version" in sys.argv:
    print("2.1.332 (Claude Code)")
elif "--help" in sys.argv:
    print("--bare --restricted --safe-mode --tools --no-chrome --disable-slash-commands --setting-sources "
          "--strict-mcp-config --permission-mode --permission-prompts --agents --settings --no-session-persistence "
          "--mcp-config --allowedTools --print --verbose --input-format --output-format")
    print("Admin-managed (policy) settings and the hooks of managed plugins still apply.")
elif sys.argv[-3:] == ["plugin", "list", "--json"]:
    print(json.dumps([{"enabled": True}] if Path(MANAGED).exists() else []))
else:
    Path(STARTED).touch()
    event = json.loads(input())
    assert event["request"]["subtype"] == "initialize"
    payload = json.loads(cfg.read_text())
    endpoint = os.environ.get("ANTHROPIC_BASE_URL")
    def response(subtype, data):
        return json.dumps({"type": "control_response", "response": {"subtype": "success", "request_id": subtype,
                          "response": data}})
    print(response("initialize", {"commands": [], "agents": payload.get("sdk_agents", []),
                                  "capabilities": []}), flush=True)
    assert json.loads(input())["request"]["subtype"] == "mcp_status"
    config = json.loads(sys.argv[sys.argv.index("--mcp-config")+1])["mcpServers"]["polyglot"]
    server = {"config":config, "name":"polyglot", "transport":"stdio", "source":"dynamic", "scope":"dynamic",
              "status":"connected", "tools":[{"name":t.split("__")[-1]} for t in payload["names"]]}
    print(response("mcp_status", {"mcpServers":[server]}), flush=True)
    assert json.loads(input())["request"] == {"subtype":"get_context_usage", "detail":"summary"}
    actual = payload["init"] if endpoint else json.loads(Path(LIVE).read_text())
    context = dict(payload["context"])
    if not endpoint:
        context["mcpTools"] = [{**context["mcpTools"][0], "name":t} for t in actual["tools"]]
    print(response("get_context_usage", context), flush=True)
    if endpoint:
        assert os.environ["ANTHROPIC_API_KEY"] == "local-inventory-fixture"
        assert endpoint.startswith("http://127.0.0.1:")
        assert json.loads(input())["message"]["content"] == "Inventory fixture."
        print(json.dumps(actual), flush=True)
        tools = [{"name": t, "description": "fixture", "input_schema": payload["schemas"].get(t, {})}
                 for t in payload["wire"]]
        if payload.get("defer"):
            tools[0]["defer_loading"] = True
        req = urllib.request.Request(endpoint + "/v1/messages", json.dumps({"tools":tools}).encode(),
                                     {"Content-Type": "application/json"})
        try:
            urllib.request.urlopen(req)
        except urllib.error.HTTPError as error:
            assert error.code == 400
        print(json.dumps({"type":"result","is_error":True}), flush=True)
    else:
        assert os.environ["ANTHROPIC_API_KEY"] == "test-only-fake-provider-key"
        for line in sys.stdin:
            seen.write_text(line)
            print(json.dumps(actual), flush=True)
            print(json.dumps({"type":"result","subtype":"success","is_error":False,"result":"fixture result"}), flush=True)
'''.replace("FIXTURE", repr(str(fixture))).replace("OBSERVED", repr(str(observed))).replace(
        "MANAGED", repr(str(managed))).replace("STARTED", repr(str(started))).replace("LIVE", repr(str(live_payload))))
    fake.chmod(0o755)

    async def go():
        async def handler(req):
            assert req.path == "/api/signals"
            return web.json_response({**ENVELOPE, "signals": []})

        async def run(url, arg, with_auth=True):
            env = {"PATH": str(binary) + os.pathsep + os.defpath, "POLYGLOT_URL": url}
            if with_auth:
                env["ANTHROPIC_API_KEY"] = "test-only-fake-provider-key"
            proc = await asyncio.create_subprocess_exec(str(script), arg, env=env,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
            stdout, stderr = await asyncio.wait_for(proc.communicate(), 45)
            return proc.returncode, (stdout + stderr).decode()

        async with local_http(handler) as url:
            init = {"type": "system", "subtype": "init", "agents": [], "skills": [], "hooks": [], "plugins": [],
                    "slash_commands": [], "tools": ["mcp__polyglot__" + row[0] for row in TEST_CASES],
                    "mcp_servers": [{"name": "polyglot", "status": "connected", "source": "dynamic"}]}
            async with Client(transport(url)) as client:
                schemas = {"mcp__polyglot__" + t.name: t.input_schema for t in await client.list_tools()}
            context = {"agents": [], "memoryFiles": [], "mcpInstructions": [],
                "messageBreakdown": {"toolCallsByType": [], "attachmentsByType": []},
                "categories": [{"id": key, "name": name, "kind": kind} for key, name, kind in [
                    ("system_prompt", "System prompt", "used"), ("mcp_tools", "MCP tools", "used"),
                    ("autocompact_buffer", "Autocompact buffer", "buffer"), ("free_space", "Free space", "free")]],
                "mcpTools": [{"name": t, "serverName": "polyglot", "isLoaded": False, "tokens": 12}
                             for t in init["tools"]]}
            for change in [
                {"memoryFiles": ["unexpected"]}, {"mcpInstructions": ["unexpected"]},
                {"systemTools": ["Agent"]}, {"deferredBuiltinTools": ["Read"]},
                {"categories": [*context["categories"], {"id": "skills", "name": "Skills", "kind": "used"}]},
                {"mcpTools": [{**t, "serverName": "other"} for t in context["mcpTools"]]},
                {"messageBreakdown": {**context["messageBreakdown"], "toolCallTokens": 1}},
            ]:
                with pytest.raises(ValueError):
                    claude_demo.check_context({**context, **change})
            inventory = {"init": init, "wire": init["tools"], "names": init["tools"],
                         "schemas": schemas, "context": context}
            fixture.write_text(json.dumps(inventory))
            managed.touch()
            code, output = await run(url, "A stage sentence")
            assert code and "1 enabled plugin" in output and not started.exists()
            managed.unlink()
            for changed_init in [
                {**init, "tools": [*init["tools"], "Bash"]},
                {**init, "mcp_servers": [*init["mcp_servers"], {"name": "other", "status": "connected"}]},
                {**init, "hooks": ["managed"]},
                {**init, "connectors": [{"tools": ["browser"]}]},
                {k: v for k, v in init.items() if k != "plugins"},
                {"type": "assistant", "message": {"role": "assistant", "content": json.dumps(init)}},
            ]:
                fixture.write_text(json.dumps({**inventory, "init": changed_init}))
                code, output = await run(url, "A stage sentence")
                assert code and "UNVERIFIED" in output and not observed.exists()
            for changed in [
                {**inventory, "wire": [*init["tools"], "Agent"]},
                {**inventory, "wire": init["tools"][:-1]},
                {**inventory, "wire": [*init["tools"][:-1], init["tools"][0]]},
                {**inventory, "sdk_agents": [{"name": "unknown", "description": "fixture"}]},
                {**inventory, "schemas": {**schemas, init["tools"][0]: {"type": "any"}}},
                {**inventory, "defer": True},
                {**inventory, "context": {**context, "agents": [{"agentType": "Explore"}]}},
                {**inventory, "init": {**init, "capabilities": ["unknown"]}},
            ]:
                fixture.write_text(json.dumps(changed))
                code, output = await run(url, "A stage sentence")
                assert code and not observed.exists()
            fixture.write_text(json.dumps(inventory))
            code, output = await run(url, "A stage sentence", with_auth=False)
            assert code and "Stage sentence withheld" in output and not observed.exists()
            live_payload.write_text(json.dumps({**init, "tools": [*init["tools"], "Read"]}))
            code, output = await run(url, "A stage sentence")
            assert code and "UNVERIFIED" in output and not observed.exists()
            live_payload.write_text(json.dumps(init))
            code, output = await run(url, "A stage sentence")
            assert code == 0 and "fixture result" in output
            assert json.loads(observed.read_text())["message"]["content"] == "A stage sentence"
        # Same port after the loopback daemon has shut down.
        code, output = await run(url, "--check")
        assert code and "Polyglot unavailable" in output

    asyncio.run(go())


def test_pending_reset_mcp_error_explains_when_to_retry(monkeypatch):
    async def go():
        async def handler(req):
            return web.json_response({**ENVELOPE, "ok": False, "error": "reset_pending_retry"}, status=409)

        async with local_http(handler) as url:
            monkeypatch.setenv("POLYGLOT_URL", url)
            with pytest.raises(api.ToolError, match="reset_pending_retry.*reconnect"):
                await api.propose_rule(action="amma_light_on", trigger="call_button")
    asyncio.run(go())
