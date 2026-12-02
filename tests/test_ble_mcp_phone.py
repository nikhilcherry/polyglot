"""Exercise the shipped phone page in Chromium against an in-memory BLE MCP board."""
import asyncio
from pathlib import Path

import pytest
from aiohttp import web
from aiohttp.test_utils import TestServer

from test_web_stage import browser


PAGE = Path(__file__).parents[1] / "docs/ac-remote.html"
BOARD = r"""
const enc = new TextEncoder(), dec = new TextDecoder();
const board = window.board = {authWrites:[], messages:[], lengths:[], order:[]};
const realTimeout = window.setTimeout.bind(window);
window.setTimeout = (callback, delay, ...args) => {
    if (delay === 45000) board.expireRequest = callback;
    return realTimeout(callback,delay,...args);
};
const dev = new EventTarget(), auth = new EventTarget(), rpc = new EventTarget();
const chars = [null, {}, auth, {}, rpc];
let wire = [], toolCall = null;
function notify(ch, bytes) {
    // An offset DataView and packet boundaries inside multibyte UTF-8 exercise the transport.
    const framed = new Uint8Array(bytes.length+2);
    framed.set(bytes,1);
    ch.value = new DataView(framed.buffer,1,bytes.length);
    ch.dispatchEvent(new Event("characteristicvaluechanged"));
}
function send(id, result) {
    const raw = enc.encode(JSON.stringify({jsonrpc:"2.0",id,result})+"\n");
    for(let i=0; i<raw.length; i+=3) notify(rpc, raw.slice(i,i+3));
}
board.finish = text => { send(toolCall.id,{content:[{type:"text",text}]}); toolCall=null; };
board.wrongId = () => send(99999,{content:[{type:"text",text:"IR SENT OFF"}]});
board.drop = () => dev.gatt.disconnect();
auth.startNotifications = async () => { board.order.push("auth-subscribe"); return auth; };
rpc.startNotifications = async () => { board.order.push("rpc-subscribe"); return rpc; };
chars[1].writeValueWithResponse = async bytes => {
    const cmd = dec.decode(bytes);
    board.authWrites.push(cmd);
    board.order.push("auth-write");
    notify(auth,enc.encode(cmd==="AUTH 123456"?"OK unlocked":"ERR PIN"));
};
chars[3].writeValueWithResponse = async bytes => {
    if (bytes.length > 20 || !board.order.includes("rpc-subscribe")) throw Error("invalid chunk");
    board.lengths.push(bytes.length);
    for(const b of bytes) {
        if(b!==10){wire.push(b); continue}
        const m=JSON.parse(dec.decode(new Uint8Array(wire))); wire=[];
        board.messages.push(m);
        if(m.jsonrpc!=="2.0") throw Error("bad protocol");
        if(m.method==="initialize") send(m.id,{protocolVersion:"2025-11-25",capabilities:{tools:{}},serverInfo:{name:"Polyglot · Δ",version:"1"}});
        else if(m.method==="notifications/initialized"){if("id" in m) throw Error("notification has id");}
        else if(m.method==="tools/list") send(m.id,{tools:["ac_turn_on","ac_turn_off","ac_status"].map(name=>({name,inputSchema:{type:"object",properties:{}}}))});
        else if(m.method==="tools/call") toolCall=m;
        else throw Error("unknown method");
    }
};
dev.name = "Polyglot AC A";
dev.gatt = {connected:false, connect:async function(){this.connected=true;return this},
    disconnect:function(){this.connected=false;wire=[];toolCall=null;dev.dispatchEvent(new Event("gattserverdisconnected"));},
    getPrimaryService:async id=>{
      if(id!=="8ce21000-2a89-448d-975c-8875a04fa451") throw Error("wrong service");
      return {getCharacteristic:async uuid=>chars.find((c,i)=>c && uuid===id.replace("1000","100"+i))};
    }};
Object.defineProperty(navigator,"bluetooth",{configurable:true,value:{requestDevice:async()=>dev}});
"""


@pytest.mark.parametrize("width", [390, 1280])
def test_phone_power_tools_over_ble(width):
    async def serve(_):
        return web.FileResponse(PAGE)

    async def check():
        app = web.Application()
        app.router.add_get("/", serve)
        async with TestServer(app, host="127.0.0.1") as server:
            async with browser(str(server.make_url("/")), ready=("h1","AC remote"), init_script=BOARD) as p:
                await p.viewport(width, 850)
                assert await p.js("document.documentElement.scrollWidth <= innerWidth")
                await p.click("#connect")
                await p.has("#link-status","locked")
                assert await p.js("!board.authWrites.length && !board.messages.length")
                await p.value("#pin","123456")
                await p.click("#unlock")
                await p.has("#link-status","MCP connected")
                assert await p.js("board.order") == ["auth-subscribe", "auth-write", "rpc-subscribe"]
                handshake = await p.js("board.messages")
                assert [m["method"] for m in handshake] == ["initialize","notifications/initialized","tools/list"]
                assert handshake[0]["params"]["protocolVersion"] == "2025-11-25"
                for button,expected,reply in [("on","ac_turn_on","IR SENT 24C"),("off","ac_turn_off","IR SENT OFF")]:
                    await p.click("#"+button)
                    await p.wait("board.messages.at(-1).params.name === '"+expected+"'")
                    await p.js("board.wrongId();document.querySelector('#on').click();document.querySelector('#off').click()")
                    assert await p.js("document.querySelector('#on').disabled && document.querySelector('#off').disabled")
                    await p.js("board.finish('"+reply+"')")
                    await p.has("#result",reply)
                await p.click("#status")
                await p.wait("board.messages.at(-1).params.name === 'ac_status'")
                await p.js("board.finish('STATUS OFF')")
                await p.has("#result","STATUS OFF")
                calls = await p.js("board.messages.filter(m=>m.method==='tools/call').map(m=>m.params)")
                assert calls == [{"name":s,"arguments":{}} for s in ["ac_turn_on","ac_turn_off","ac_status"]]
                assert await p.js("board.authWrites") == ["AUTH 123456"]
                assert await p.js("Math.max(...board.lengths)") == 20
                # Losing either the response or the link leaves the power outcome unresolved.
                await p.click("#on")
                await p.wait("board.messages.at(-1).params.name === 'ac_turn_on'")
                await p.js("board.drop()" if width == 390 else "board.expireRequest()")
                await p.has("#result","read AC status")
                await p.click("#connect")
                await p.has("#link-status","locked")
                await p.value("#pin","123456")
                await p.click("#unlock")
                await p.has("#link-status","MCP connected")
                assert await p.js("document.querySelector('#on').disabled && !document.querySelector('#status').disabled")
                assert await p.js("board.messages.filter(m=>m.params?.name==='ac_turn_on').length") == 2
                await p.click("#status")
                await p.wait("board.messages.at(-1).params.name === 'ac_status'")
                await p.js("board.finish('STATUS 24C')")
                await p.has("#result","STATUS 24C")
                assert not await p.js("document.querySelector('#off').disabled")

    asyncio.run(check())


@pytest.mark.parametrize("adjustable", [False, True])
def test_node_b_repeat_controls(adjustable):
    async def serve(_):
        return web.FileResponse(PAGE)

    async def check():
        app = web.Application()
        app.router.add_get("/", serve)
        board = BOARD.replace("Polyglot AC A", "Polyglot AC B").replace(
            '"ac_turn_off","ac_status"]', '"ac_turn_off","ac_status","ac_repeat_cool_24","ac_stop_repeat","ac_repeat_status"]')
        if adjustable:
            board = board.replace('"ac_repeat_cool_24"', '"ac_repeat_cool_24","ac_configure_repeat"')
        async with TestServer(app, host="127.0.0.1") as server:
            async with browser(str(server.make_url("/")), ready=("h1", "AC remote"), init_script=board) as p:
                await p.click("#connect")
                await p.has("#link-status", "locked")
                await p.value("#pin", "123456")
                await p.click("#unlock")
                await p.has("#link-status", "MCP connected")
                assert await p.js("!document.querySelector('#repeat').hidden && !board.messages.some(m=>m.method==='tools/call')")
                assert await p.js("!document.querySelector('#repeat-settings').hidden") == adjustable
                if adjustable:
                    await p.value("#repeat-temperature", "30")
                    await p.value("#repeat-ir", "750")
                    await p.value("#repeat-radio", "2500")
                    await p.click("#repeat-start")
                    await p.wait("board.messages.at(-1).params.name === 'ac_configure_repeat'")
                    assert await p.js("board.messages.at(-1).params.arguments") == dict(temperature_c=30, ir_interval_ms=750, radio_interval_ms=2500)
                    await p.js("board.finish('REPEATING 30C')")
                    await p.has("#repeat-result", "REPEATING 30C")
                for button, name, response, display in [
                    ("repeat-start", "ac_repeat_cool_24", "REPEATING 24C", "REPEATING 24C"),
                    ("repeat-status", "ac_repeat_status", "ON ACK 4", "acknowledgments: 4"),
                    ("repeat-stop", "ac_stop_repeat", "REPEAT STOPPED", "REPEAT STOPPED"),
                ]:
                    if adjustable and button == "repeat-start":
                        continue
                    await p.click("#" + button)
                    await p.wait(f"board.messages.at(-1).params.name === '{name}'")
                    await p.js(f"board.finish('{response}')")
                    await p.has("#repeat-result", display)
                await p.click("#disconnect")
                assert await p.js("document.querySelector('#repeat').hidden")

    asyncio.run(check())
