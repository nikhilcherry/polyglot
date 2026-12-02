"""Native MCP lifecycle, allowlisted dispatch and asynchronous command completion."""
import asyncio
import ctypes.util
import json
import os
import shlex
import subprocess
from pathlib import Path

import pytest
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client


ROOT = Path(__file__).resolve().parents[2]
LATEST = "2025-11-25"
OLDER = "2025-06-18"


@pytest.fixture(scope="module")
def server(tmp_path_factory):
    src = ROOT / "firmware/node/src"
    binary = tmp_path_factory.mktemp("ac-mcp") / "server"
    flags = subprocess.run(["pkg-config", "--cflags", "--libs", "libcjson"], capture_output=True, text=True)
    if flags.returncode == 0:
        cjson = shlex.split(flags.stdout)
    else:
        # Debian's cJSON runtime can also use the IDF header shipped with the firmware toolchain.
        cores = [Path(os.environ.get("PLATFORMIO_CORE_DIR", ROOT / ".pio-core")), Path.home() / ".platformio"]
        headers = [p / "packages/framework-arduinoespressif32/tools/sdk/esp32s3/include/json/cJSON" for p in cores]
        include = next((p for p in headers if (p / "cJSON.h").is_file()), None)
        library = ctypes.util.find_library("cjson")
        assert include and library, "Install the libcjson-dev package for native AC MCP tests"
        cjson = [f"-I{include}", f"-l:{library}"]
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
        "-DPOLYGLOT_AC_REMOTE=1", f"-I{src}", ROOT / "tests/ac_native/mcp.cpp",
        src / "app/finale_ac_mcp.cpp", *cjson, "-o", binary,
    ], check=True, timeout=45)
    return str(binary)


def request(method, id=None, params=None):
    message = dict(jsonrpc="2.0", method=method)
    if id is not None:
        message["id"] = id
    if params is not None:
        message["params"] = params
    return json.dumps(message, separators=(",", ":"))


def init(version=LATEST):
    return request("initialize", 1, dict(protocolVersion=version, capabilities={}, clientInfo=dict(name="📱", version="1")))


def tool(name, id, **params):
    return request("tools/call", id, dict(name=name, **params))


def run(server, lines):
    data = subprocess.check_output([server], input="\n".join(lines) + "\n", text=True, timeout=10)
    result = [json.loads(line) if line.startswith("{") else line for line in data.splitlines()]
    assert len(result) == len(lines)
    return result


@pytest.mark.parametrize("offered,selected", [(LATEST, LATEST), (OLDER, OLDER), ("later", LATEST)])
def test_lifecycle(server, offered, selected):
    early, init_result, waiting, ack, listing, ping = run(server, [
        request("ping", 0), init(offered), request("tools/list", 2),
        request("notifications/initialized"), request("tools/list", 3), request("ping", "phone"),
    ])
    assert early["result"] == {}
    assert init_result["result"]["protocolVersion"] == selected
    assert init_result["result"]["capabilities"] == {"tools": {}}
    assert waiting["error"]["code"] == -32002 and ack == "-"
    assert ping["result"] == {} and ping["id"] == "phone"
    tools = listing["result"]["tools"]
    assert {t["name"] for t in tools} == {"ac_turn_on", "ac_turn_off", "ac_status"}
    assert all(t["inputSchema"] == dict(type="object", properties={}, additionalProperties=False) for t in tools)


def test_async_and_reconnect(server):
    id = 'invocation/"📱'
    out = run(server, [
        init(), request("notifications/initialized"), tool("ac_turn_on", id, arguments={}),
        tool("ac_turn_on", id), tool("ac_turn_off", 2), tool("ac_turn_off", None), "!count",
        "!done IR SENT 24C", "!done IR SENT 24C", tool("ac_status", 3), tool("ac_turn_off", 4),
        "!done TIMEOUT", "!count", tool("ac_turn_on", 5), "!reset", "!done IR SENT OFF",
        tool("ac_turn_off", 1), "!count",
    ])
    assert out[2] == "-" and out[3]["error"]["code"] == -32600
    assert out[4]["result"]["isError"] and out[4]["result"]["content"][0]["text"] == "BUSY"
    assert out[5:7] == ["-", "1 ON"]
    assert out[7] == dict(jsonrpc="2.0", id=id, result=dict(content=[dict(type="text", text="IR SENT 24C")], isError=False))
    assert out[8] == "-" and out[9]["result"]["content"][0]["text"] == "STATUS OFF"
    assert out[10] == "-" and out[11]["result"]["isError"] and out[12] == "3 OFF"
    assert out[13:16] == ["-", "-", "-"] and out[16]["error"]["code"] == -32002 and out[17] == "4 ON"


def test_bad_requests_cannot_dispatch(server):
    bad_args = [None, [], {"temperature": 24}, 17, ""]
    raw = tool("ac_turn_on", 25, arguments={})
    frames = [
        *(tool("ac_turn_on", i + 3, arguments=v) for i,v in enumerate(bad_args)),
        tool("ac_turn_on", 10, command="anything"), tool("ac_status", 11, _meta=False),
        tool("UP", 12), request("other/method", 13), request("initialize", 14),
        raw.replace('"name":', '"name":"ac_turn_off","name":'),
        raw.replace("ac_turn_on", r"ac_turn_on\u0000ignored"),
        raw.replace("ac_turn_on", r"ac_turn_on\u0XX0"),
        raw.replace("ac_turn_on", r"ac_turn_on\ud800"),
        raw.replace("ac_turn_on", r"ac_turn_on\uffff\udc00"),
        raw.replace("25", "025"), raw + "garbage", raw + (" " * 1024),
        raw.replace("25", "null"), raw.replace("25", "1.5"),
    ]
    out = run(server, [init(), request("notifications/initialized"), *frames, "!count"])
    assert all("error" in r for r in out[2:-1])
    assert [r["error"]["code"] for r in out[2:2+len(bad_args)]] == [-32602] * len(bad_args)
    assert out[-1] == "0 "


def test_relay_completion_and_bounded_id_history(server):
    start = [init(), request("notifications/initialized"), "!relay"]
    result = run(server, [*start, tool("ac_status", 2), "!done STATUS UNKNOWN",
                          tool("ac_status", 3), "!done NO ACK", "!count"])
    assert result[3] == "-" and result[4]["id"] == 2 and not result[4]["result"]["isError"]
    assert result[5] == "-" and result[6]["id"] == 3 and result[6]["result"]["isError"]
    assert result[7] == "2 STATUS"

    # Joining separated ranges keeps long sessions with ascending integer IDs inexpensive.
    out = run(server, [*start, *(request("ping", i) for i in [3,5,7,9,11,13,15,2,4,6,8,10,12,14]),
                       *(request("ping", i) for i in range(16, 250)), tool("ac_turn_on", 200), "!count"])
    assert all(m["result"] == {} for m in out[3:-2])
    assert out[-2]["error"]["code"] == -32600 and out[-1] == "0 "
    out = run(server, [*start, *(request("ping", f"phone-{i}") for i in range(64)),
                       tool("ac_turn_off", "new"), "!count", "!reset", init(), request("notifications/initialized"),
                       tool("ac_turn_off", "new"), "!done IR SENT OFF"])
    assert out[67]["error"]["code"] == -32001 and out[68] == "0 "
    assert out[-1]["id"] == "new" and not out[-1]["result"]["isError"]


def test_real_mcp_client(server):
    async def exchange():
        async with stdio_client(StdioServerParameters(command=server, args=["sdk"])) as streams:
            async with ClientSession(*streams) as client:
                hello = await client.initialize()
                assert hello.model_dump(by_alias=True)["protocolVersion"] == LATEST
                assert {t.name for t in (await client.list_tools()).tools} == {"ac_turn_on", "ac_turn_off", "ac_status"}
                for name, expected in (("ac_turn_on", "IR SENT 24C"), ("ac_turn_off", "IR SENT OFF"), ("ac_status", "STATUS OFF")):
                    result = await client.call_tool(name, {})
                    assert not result.model_dump(by_alias=True)["isError"] and result.content[0].text == expected

    asyncio.run(exchange())


def test_node_b_reverse_radio_tools(server):
    out = run(server, ["!nodeB", init(), request("notifications/initialized"),
                       request("tools/list", 2), tool("ac_repeat_cool_24", 3),
                       tool("ac_repeat_status", 4), tool("ac_stop_repeat", 5),
                       tool("ac_repeat_off", 6)])
    assert {t["name"] for t in out[3]["result"]["tools"]} == {
        "ac_turn_on", "ac_turn_off", "ac_status", "ac_repeat_cool_24", "ac_repeat_status", "ac_stop_repeat", "ac_configure_repeat",
        "ac_repeat_off",
    }
    for response, expected in zip(out[4:], ["REPEATING 24C", "ON ACK 3", "REPEAT STOPPED", "REPEATING OFF"], strict=True):
        assert response["result"] == {"content": [{"type": "text", "text": expected}], "isError": False}


def test_configurable_repeat(server):
    args = dict(temperature_c=17, ir_interval_ms=1000, radio_interval_ms=10000)
    bad = [args | dict(temperature_c=31), args | dict(ir_interval_ms=0),
           args | dict(radio_interval_ms=2147483648), args | dict(ir_interval_ms=1.5),
           args | dict(other=1)]
    results = run(server, ["!nodeB", init(), request("notifications/initialized"),
                           tool("ac_configure_repeat", 2, arguments=args), "!count",
                           *(tool("ac_configure_repeat", 3+i, arguments=value) for i,value in enumerate(bad)),
                           "!count"])
    assert results[3]["result"] == {"content":[{"type":"text","text":"REPEATING 17C"}], "isError":False}
    assert results[4] == results[-1] == "1 COOL 17 1000 10000"
    assert all(item["error"]["code"] == -32602 for item in results[5:-1])
