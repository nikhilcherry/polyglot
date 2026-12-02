"""Drive the shipped stage page with a single offline Chromium and real SimHub API."""
import asyncio
import base64
import json
import os
import shutil
import tempfile
from contextlib import asynccontextmanager
from pathlib import Path

from aiohttp import ClientSession
from aiohttp.test_utils import TestServer

from polyglot.daemon import Polyglot, make_app
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock
from polyglot.simremote import Frame


class Page:
    def __init__(self, socket):
        self.socket = socket
        self.seq = 0
        self.exceptions = 0

    async def cdp(self, method, **params):
        self.seq += 1
        await self.socket.send_json({"id": self.seq, "method": method, "params": params})
        while True:
            msg = await asyncio.wait_for(self.socket.receive_json(), 10)
            if msg.get("method") == "Runtime.exceptionThrown":
                self.exceptions += 1
            if msg.get("id") == self.seq:
                assert "error" not in msg, method
                return msg.get("result", {})

    async def js(self, expression):
        data = await self.cdp("Runtime.evaluate", expression=expression, returnByValue=True)
        assert "exceptionDetails" not in data, expression
        return data["result"].get("value")

    async def wait(self, expression):
        async with asyncio.timeout(32):
            while not await self.js(expression):
                await asyncio.sleep(0.03)

    async def has(self, selector, text):
        await self.wait(f"document.querySelector({json.dumps(selector)})?.innerText.toLowerCase()"
                        f".includes({json.dumps(text.lower())})")

    async def key(self, key, code):
        for kind in ("keyDown", "keyUp"):
            await self.cdp("Input.dispatchKeyEvent", type=kind, key=key, code=key,
                           windowsVirtualKeyCode=code, nativeVirtualKeyCode=code,
                           text="\r" if key == "Enter" and kind == "keyDown" else "")

    async def click(self, selector):
        target = f"document.querySelector({json.dumps(selector)})"
        await self.wait(f"{target}?.offsetWidth > 0 && !{target}.disabled")
        await self.js(f"{target}.focus()")
        await self.key("Enter", 13)

    async def value(self, selector, value, event="input"):
        target = f"document.querySelector({json.dumps(selector)})"
        await self.js(f"{target}.value={json.dumps(str(value))};"
                      f"{target}.dispatchEvent(new Event({json.dumps(event)}, {{bubbles:true}}))")

    async def viewport(self, width, height):
        await self.cdp("Emulation.setDeviceMetricsOverride", width=width, height=height,
                       deviceScaleFactor=1, mobile=False)
        await self.wait(f"window.innerWidth === {width}")

    async def screenshot(self, name):
        # This optional folder is outside the repository during evidence collection.
        folder = os.environ.get("POLYGLOT_WEB_EVIDENCE_DIR")
        if folder:
            dest = Path(folder)
            dest.mkdir(parents=True, exist_ok=True)
            await self.js("window.scrollTo(0, 0)")
            data = await self.cdp("Page.captureScreenshot", format="png")
            (dest / f"{name}.png").write_bytes(base64.b64decode(data["data"]))


@asynccontextmanager
async def browser(url, *, ready=("#connection", "Node A connected"), init_script=None):
    binary = (os.environ.get("POLYGLOT_CHROME") or shutil.which("google-chrome") or
              shutil.which("chromium") or shutil.which("chromium-browser"))
    assert binary, "Install Chrome or Chromium, or set POLYGLOT_CHROME to its executable."
    with tempfile.TemporaryDirectory(prefix="polyglot-stage-browser-") as profile:
        # The proxy's unreachable loopback port and disabled resolver isolate background traffic.
        proc = await asyncio.create_subprocess_exec(
            binary, "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
            "--disable-background-networking", "--disable-component-update", "--disable-sync",
            "--disable-extensions", "--disable-breakpad", "--disable-dev-shm-usage",
            "--proxy-server=http://127.0.0.1:9", "--proxy-bypass-list=127.0.0.1",
            "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1",
            "--remote-debugging-address=127.0.0.1", "--remote-debugging-port=0",
            f"--user-data-dir={profile}", "about:blank",
            stdout=asyncio.subprocess.DEVNULL, stderr=asyncio.subprocess.DEVNULL,
        )
        try:
            devtools = Path(profile) / "DevToolsActivePort"
            async with asyncio.timeout(10):
                while not devtools.exists():
                    assert proc.returncode is None, "Chrome could not start its headless sandbox."
                    await asyncio.sleep(.05)
            port = int(devtools.read_text().splitlines()[0])
            async with ClientSession() as session:
                async with session.get(f"http://127.0.0.1:{port}/json/list") as res:
                    target = next(t for t in await res.json() if t["type"] == "page")
                async with session.ws_connect(target["webSocketDebuggerUrl"], max_msg_size=8_000_000) as ws:
                    page = Page(ws)
                    await page.cdp("Runtime.enable")
                    await page.cdp("Page.enable")
                    if init_script:
                        await page.cdp("Page.addScriptToEvaluateOnNewDocument", source=init_script)
                    await page.viewport(1280, 720)
                    await page.cdp("Page.navigate", url=url)
                    await page.has(*ready)
                    try:
                        yield page
                        assert page.exceptions == 0, "Browser reported a script exception"
                    finally:
                        if not ws.closed:
                            await ws.send_json({"id": page.seq + 1, "method": "Browser.close"})
                            await asyncio.wait_for(proc.wait(), 10)
        finally:
            if proc.returncode is None:
                proc.terminate()
                await asyncio.wait_for(proc.wait(),10)


async def teach(page, hub, temperature):
    for i in range(2):
        await page.value("#teach-temp", temperature)
        await page.click("#request")
        await page.has("#capture", "waiting")
        old_count = hub.node.seq
        await page.value("#remote-temp", temperature)
        assert hub.node.seq == old_count
        hub.clock.advance(1000)
        await page.click("#press-temp")
        await page.has("#capture", "I saw")
        assert hub.node.seq == old_count + 1
        hub.clock.advance(700)
        await page.click("#confirm")
        await page.has("#teach-progress", f"{temperature}°C · {i + 1}/2")


async def check_press(page, hub, selector, result):
    await page.click("#arm")
    await page.has("#comparison .result", "waiting for first press")
    hub.clock.advance(1000)
    await page.click(selector)
    await page.has("#comparison .result", "checking release")
    hub.clock.advance(700)
    await page.has("#comparison .result",result)


async def run_stage(tmp_path, monkeypatch):
    hub = SimHub(clock=SimClock(manual=True))
    pg = Polyglot(hub, tmp_path)
    async with TestServer(make_app(pg), host="127.0.0.1") as server:
        async with browser(str(server.make_url("/"))) as page:
            await page.key("Tab", 9)
            assert await page.js("document.activeElement.matches('.skip')")
            await page.key("Enter", 13)
            assert await page.js("document.activeElement.id === 'workspace'")
            await page.screenshot("teach-1280x720")
            await page.click("#start-exp")
            await page.has("#exp-status","running")
            first = pg.experiments.exp["id"]
            await page.click("[data-stage=predict]")
            await page.value("#judge-temp",25)
            await page.click("#solve")
            await page.has("#solution","abstain")
            await page.click("[data-stage=teach]")
            for t in (18,21,28):
                await teach(page,hub,t)
            await page.click("[data-stage=predict]")
            await page.value("#judge-temp",21)
            assert await page.js("document.querySelector('#lock').disabled")
            await page.value("#judge-temp",25)
            await page.click("#lock")
            await page.has("#comparison .result","ready to check")
            assert await page.js("document.querySelector('#comparison .hash').innerText.length > 64")
            await page.click("#simulator summary")
            await check_press(page,hub,"[data-sim=unknown_remote]","bad capture")
            await page.value("#remote-temp",25)
            await check_press(page,hub,"#press-temp","match")
            await page.has("#comparison","All 48 bits match across 2 parts.")
            # Keep the closed journal lightweight even as checks accumulate.
            assert await page.js("document.querySelectorAll('#records .byte, #records .records-list li').length") == 0
            await page.click("#records [data-detail=captures] summary")
            await page.has("#records .records-list", "Capture #1")
            await page.click("#records [data-detail=captures] summary")
            assert "BAD CAPTURE" in await page.js("document.querySelector('#comparison').innerText")
            await page.js("window.scrollTo(0, 0)")
            assert await page.js("""(() => {
                const row = document.querySelector('#comparison .prior-attempts').getBoundingClientRect();
                return row.top >= 0 && row.bottom <= innerHeight;
            })()""")
            assert await page.js("document.querySelectorAll('#comparison .bit-diff').length === 0")
            for width,height in [(1280,720),(1920,1080),(390,844)]:
                await page.viewport(width,height)
                assert await page.js("document.documentElement.scrollWidth <= innerWidth")
                assert await page.js("""Array.from(document.querySelectorAll('#comparison .byte')).every(b=>{
                  const [upper,lower]=Array.from(b.children).map(s=>s.getBoundingClientRect());
                  return upper.width>0 && upper.x===lower.x && lower.top>=upper.bottom &&
                    lower.right<=innerWidth;
                })""")
                await page.screenshot(f"match-{width}x{height}")
                # A 512-bit layout fixture exercises the same byte cells at the
                # supported maximum. It never enters a saved experiment or image.
                assert await page.js("""(() => {
                  const part=document.querySelector('#comparison .part').cloneNode(true);
                  const grid=part.querySelector('.bit-block'), byte=grid.querySelector('.byte');
                  grid.replaceChildren(...Array.from({length:64},()=>byte.cloneNode(true)));
                  document.querySelector('#comparison').append(part);
                  try {
                    const cells=Array.from(grid.querySelectorAll('.byte'));
                    return cells.every(c=>c.getBoundingClientRect().right<=innerWidth &&
                      c.children[0].getBoundingClientRect().x===c.children[1].getBoundingClientRect().x) &&
                      cells.at(-1).getBoundingClientRect().top>cells[0].getBoundingClientRect().top;
                  } finally { part.remove(); }
                })()""")
            await page.viewport(1280,720)
            await page.click("#stop")
            await page.has("#stream","stopped")
            await page.click("[data-stage=rule]")
            await page.click("#parse")
            await page.has("#drafts","18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered.")
            await page.value("#sentence", "If Amma sets the AC below 24, turn off my light")
            assert "Turn on Amma’s light" in await page.js("document.querySelector('.draft').innerText")
            await page.click("[data-command=reject]")
            await page.has("#drafts","rejected")
            await page.click("#parse")
            await page.has("#drafts","pending")
            assert "Turn off Amma’s light" in await page.js("document.querySelector('.draft').innerText")
            await page.click("[data-command=reject]")
            await page.wait("!document.querySelector('[data-command=approve]')")
            await page.value("#sentence", "If Amma sets the AC below 24, turn on my light")
            await page.click("#parse")
            await page.has(".draft","pending")
            await page.click("[data-command=approve]")
            await page.has("#drafts","active on node")
            await page.value("#remote-temp",23)
            hub.clock.advance(1000)
            await page.click("#press-temp")
            await page.wait("!document.querySelector('#press-temp').disabled")
            await hub.settle()
            await page.has("#light","bulbs on · confirmed")
            await page.screenshot("rule-active-1280x720")

            await page.click("[data-stage=teach]")
            await page.click("#start-exp")
            await page.has("#exp-status","running")
            second = pg.experiments.exp["id"]
            await page.wait("document.querySelector('#history').options.length === 2")
            await page.value("#history",first,"change")
            await page.has("#records","BAD CAPTURE / MATCH")
            assert pg.experiments.exp["id"] == second != first
            await page.click("#records details:nth-of-type(2) summary")
            await page.has("#records","Attempt 2")
            for t in (18,21,28):
                await teach(page,hub,t)
            await page.click("[data-stage=predict]")
            await page.value("#judge-temp",24)
            await page.click("#lock")
            await page.has("#comparison","24°C")
            await page.value("#remote-temp",23)
            await check_press(page,hub,"#press-temp","mismatch")
            assert await page.js("document.querySelectorAll('#comparison .bit-diff').length > 0")
            await page.screenshot("mismatch-1280x720")
            await page.value("#remote-temp",21)
            await check_press(page,hub,"#press-temp","invalid: already heard")
            assert "MISMATCH" in await page.js("document.querySelector('#comparison').innerText")
            # The check belongs to the live experiment even with another session in the journal.
            assert await page.js("document.querySelector('#history').value") == first
            # The target must be ready when keyboard focus arrives, before a queued toggle event.
            await page.js("""document.querySelector('#records').addEventListener('focusin', event => {
                window.bitsAtFocus = !!event.target.closest('details')?.querySelector('.bit-diff');
            }, {once:true})""")
            await page.click("#comparison a")
            assert await page.js("window.bitsAtFocus")
            assert await page.js("document.querySelector('#history').value") == ""
            await page.has("#records details[open]", "MISMATCH")
            assert await page.js("document.querySelector('#records details[open] .bit-diff') !== null")
            await page.value("#remote-temp", 24)
            await check_press(page, hub, "#press-temp", "match")
            assert await page.js("document.querySelector('#comparison .result').innerText") == "MATCH"
            await page.has("#comparison .prior-attempts", "1 MISMATCH")
            await page.screenshot("match-after-mismatch-1280x720")
            await page.click("#arm")
            await page.has("#comparison .result", "waiting for first press")
            previous_seq = hub.node.seq
            await page.click("#stop")
            await page.has("#stream","stopped")
            assert hub.node.seq == previous_seq
            assert await page.js("document.querySelector('#comparison .result').innerText") == "Stopped before first press"
            await page.has("#comparison", "A person stopped this check")
            await page.has("#records details[open]", "A person stopped this check")
            assert await page.js("document.querySelector('#comparison [aria-label=\"Heard no press\"]') !== null")
            await page.screenshot("cancelled-1280x720")
            await page.value("#history","","change")
            await page.has("#records","MISMATCH / INVALID: ALREADY HEARD")

            async def no_solver(*args):
                raise AssertionError("Exact call-button route used prediction")
            monkeypatch.setattr("polyglot.experiments.run_worker", no_solver)
            monkeypatch.setattr("polyglot.server_rules.run_worker", no_solver)
            await page.click("#change-mode")
            await page.click("#learn")
            for n in (1,2):
                hub.clock.advance(1000)
                await page.click("#press-call")
                await page.has("#exact-state", f"{n}/2")
            await page.click("#exact-draft")
            await page.has("#drafts","When call button is pressed, turn the light on.")
            assert "Turn on Amma’s light" in await page.js("document.querySelector('.draft').innerText")
            await page.click("[data-command=approve]")
            await page.wait("Array.from(document.querySelectorAll('.draft-status')).filter(x=>x.innerText.toLowerCase().includes('active on node')).length === 2")
            hub.clock.advance(1000)
            await page.click("#press-call")
            await page.wait("!document.querySelector('#press-call').disabled")
            await hub.settle()
            assert pg.snapshot()["activity"][-1]["rule"] == 2
            await page.click(".utility summary")
            await page.has("#activity","rule 2")
            maintenance = await page.js("document.querySelector('.utility').innerText")
            assert "After a cold reboot" in maintenance and "seven seconds" in maintenance
            hub.faults.arm("result_drop")
            await page.click("[data-command=off]")
            await hub.settle()
            await page.has("#light","unknown")
            await page.click("#reset")
            await page.has("#reset-result","Node A confirmed the reset")
            assert len(pg.snapshot()["signals"]) == 1 and not pg.snapshot()["rules"]
            await page.has("#records","MISMATCH")

            await page.click("[data-stage=teach]")
            await page.click("#start-exp")
            await page.has("#exp-status","running")
            hub.faults.arm("capture_loss")
            hub.clock.advance(1000)
            await page.click("#press-temp")
            await page.has("#health","Invalid capture stream")
            await page.has("#health","Choose Stop experiment before teaching a button or starting another experiment.")
            await page.has("#stream","invalid")
            assert "still read the infrared receiver" in await page.js("document.querySelector('#physical-receiver').textContent")
            assert await page.js("document.querySelector('#request').disabled")
            assert await page.js("document.querySelector('#start-exp').disabled")
            await page.click("#stop")
            await page.wait("document.querySelector('#stop').disabled")
            await page.wait("!document.querySelector('#start-exp').disabled")
            assert "choose stop experiment" not in (await page.js("document.querySelector('#health').innerText")).lower()
            # Drop a real reset reply on the fake USB link. The browser must show
            # uncertainty and drift until the node inventory can be read again.
            hub.faults.arm("disconnect_after", op="rules_clear")
            await page.click("#reset")
            await page.has("#health","reset outcome unknown")
            await page.has("#reset-result","unconfirmed")
            await page.has("#connection","disconnected")
            assert await page.js("document.querySelector('#reset').disabled")


def test_stage_keyboard_simulator_history_and_responsive_frames(tmp_path, monkeypatch):
    asyncio.run(run_stage(tmp_path, monkeypatch))


def test_rule_storage_and_ac_readback_are_independent(tmp_path):
    async def check():
        hub = SimHub(clock=SimClock(manual=True))
        hub.storage.state = "unprovisioned"
        pg = Polyglot(hub, tmp_path)
        async with TestServer(make_app(pg), host="127.0.0.1") as server:
            async with browser(str(server.make_url("/"))) as page:
                await page.click(".utility summary")
                await page.has("#rule-storage", "unprovisioned. Rule execution enabled · false")
                before = len(hub.sent_lines)
                await page.click("#read-ac")
                await page.has("#ac-readback", "No infrared captures yet. Captures · 0")
                assert [json.loads(line)["op"] for line in hub.sent_lines[before:]] == ["ac_status"]
                # Feed the existing synthetic Coolix corpus to the simulated receiver.
                corpus = Path(__file__).parent / "baseline/predict-experiment/raw.txt"
                with corpus.open() as rows:
                    row = next(line for line in rows if line.startswith("IRCoolixAC 24 "))
                timings = [int(value) for value in row.split()[2:-1]]  # exclude trailing idle gap
                hub.node.receive(Frame(timings, None), hub.clock.now_ms())
                await page.click("#read-ac")
                await page.has("#ac-readback", "0xB2BF40 (cool 24°C). Captures · 1. Timings in latest capture · 99")
                await page.wait("document.querySelector('#physical-rules').textContent.includes('require provisioning')")
                await page.click("#start-exp")
                await page.has("#exp-status", "running")
                await page.click("#stop")
                await page.has("#exp-status", "stopped")
                await page.click("#change-mode")
                await page.click("#learn")
                for presses in (1, 2):
                    hub.clock.advance(1000)
                    await page.click("#press-call")
                    await page.has("#exact-state", f"{presses}/2")
                await page.click("#exact-draft")
                await page.has("#drafts", "pending")
                assert await page.js("document.querySelector('[data-command=approve]').disabled")
                assert not await page.js("document.querySelector('[data-command=reject]').disabled")
                hub.storage.state = "corrupt"
                await pg.ordered("list", reconcile_rules=True)
                await page.wait("document.querySelector('#physical-rules').textContent.includes('corrupt')")
                assert "provision" not in await page.js("document.querySelector('#physical-rules').textContent")
                assert await page.js("document.querySelector('[data-command=approve]').disabled")
                hub.storage.state = "ok"
                await pg.ordered("list", reconcile_rules=True)
                await page.has("#rule-storage", "ok. Rule execution enabled · true")
                assert not await page.js("document.querySelector('[data-command=approve]').disabled")
                hub._transport_lost()
                await page.has("#rule-storage", "readback unavailable")
                assert await page.js("document.querySelector('#ac-readback').textContent === ''")
                assert await page.js("document.querySelector('#read-ac').disabled")
                assert pg.snapshot()["rule_storage"] is None
    asyncio.run(check())
