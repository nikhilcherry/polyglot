"""Two-sided AC control. No Bluetooth.
  laptop --USB--> Node A (RIGHT, its own IR LED) --LoRa--> Node B (LEFT, its own IR LED)
  The firmware only knows boards A and B. Wired.auto() and start_auto() map them to sides.

  room_ac.py set --left 17 --right 25      (17..30, off, on = cool 24; a side you omit keeps its setting)
  room_ac.py stop | status
  room_ac.py mcp                           (stdio MCP server)

Node A saves the command and repeats it by itself: its own IR every 1 s, and LoRa to
Node B every 30 s (B repeats IR every 1 s). It resumes at power-up, so the laptop isn't
needed. To stop: `stop`, or hold A's PRG button for 2 s. Nothing senses the ACs.
"""
import argparse, asyncio, fcntl, glob, json, os, re, subprocess, time
from contextlib import contextmanager
from pathlib import Path

LOCK = Path(__file__).with_name(".lock")
ON_TEMP = 24


class RoomError(Exception):
    pass


def setting(value):
    """None = leave this side alone, 0 = off, 17..30 = cool."""
    if value is None:
        return None
    text = str(value).strip().lower()
    if text in ("", "none", "leave"):
        return None
    if text == "off":
        return 0
    if text == "on":
        return ON_TEMP
    if re.fullmatch(r"\d{2}", text) and 17 <= int(text) <= 30:
        return int(text)
    raise RoomError(f"{value!r}: use 17 to 30, on, off, or leave")


def label(v):
    return "unchanged" if v is None else "OFF" if v == 0 else f"cool {v}C"


class Wired:
    """A's USB console: one command line, one reply line (IR sends: WAITING, then the result)."""

    def __init__(self, port):
        self.port = port

    def line(self, timeout):
        end, buf = time.monotonic() + timeout, b""
        while time.monotonic() < end:
            buf += self.port.readline()
            if buf.endswith(b"\n"):
                return buf.decode("ascii", "replace").strip()
        raise RoomError("Node A did not answer over USB")

    def settle(self):
        """Discard late replies to earlier INFO requests until the line stays quiet for 1 s."""
        quiet, end = 0, time.monotonic() + 8
        while quiet < 5 and time.monotonic() < end:
            quiet = 0 if self.port.readline() else quiet + 1   # each empty read waits 0.2 s

    def ask(self, command, timeout=3):
        self.port.reset_input_buffer()
        self.port.write(command.encode() + b"\n")
        reply = self.line(timeout)
        return self.line(5) if reply == "WAITING" else reply

    def auto(self):
        """What Node A is repeating (its own side and B's) by itself. None = silent. Counts restart with each command and when A restarts."""
        reply = self.ask("AUTO?")
        m = re.fullmatch(r"AUTO A(-?\d+) B(-?\d+) SENT (\d+) ACK (\d+)", reply)
        if not m:
            raise RoomError(f"Node A needs the matching firmware (it said: {reply})")
        right, left, sent, acks = map(int, m.groups())   # A is right, B is left
        return dict(left=None if left < 0 else left, right=None if right < 0 else right, sent=sent, acks=acks)

    def start_auto(self, left, right):
        side = lambda v: "-" if v is None else str(v)
        num = lambda v: -1 if v is None else v
        reply = self.ask(f"AUTO {side(right)} {side(left)}")   # A is right, B is left
        if reply != f"AUTO SAVED A{num(right)} B{num(left)}":
            raise RoomError(f"Node A did not save the command: {reply}")

    def duty(self):
        """LoRa airtime used in the last hour, as a percentage of A's limit."""
        m = re.fullmatch(r"DUTY (\d+) OF (\d+) PPM", self.ask("DUTY?"))
        return round(100 * int(m[1]) / int(m[2])) if m else None


def in_use(path):
    """True if another process has this port open (for example, the Polyglot daemon)."""
    real = os.path.realpath(path)
    for fd in glob.glob("/proc/[0-9]*/fd/*"):
        try:
            if os.readlink(fd) == real and f"/proc/{os.getpid()}/" not in fd:
                return True
        except OSError:
            pass
    return False


@contextmanager
def connect():
    import serial
    ports = sorted((p for p in glob.glob("/dev/serial/by-path/*") if os.path.realpath(p).startswith("/dev/ttyUSB")),
                   key=lambda p: ":2:1.0" not in p)   # A's usual USB socket first
    tried, seen = [], set()
    for path in ports:
        real = os.path.realpath(path)
        if real in seen:
            continue
        seen.add(real)
        if in_use(path):
            tried.append(f"{real}: used by another program")
            continue
        port = serial.Serial()
        port.port, port.baudrate, port.timeout, port.write_timeout, port.exclusive = path, 115200, .2, 2, True
        port.dtr = port.rts = False   # avoid holding the board in reset
        try:
            port.open()
            node, end, info = Wired(port), time.monotonic() + 7, ""   # opening the port can restart the board
            while time.monotonic() < end:
                try:
                    info = node.ask("INFO", .8)
                except RoomError:
                    continue
                if re.match(r"A IR GPIO\d+", info):
                    break
            if not re.match(r"A IR GPIO\d+ READY", info) or "USB + LoRa ready" not in info:
                tried.append(f"{real}: {info or 'no answer'}")
                continue
            node.settle()
            yield node
            return
        except (serial.SerialException, OSError) as e:
            raise RoomError(f"USB error on {real}: {e}")
        finally:
            if port.is_open:
                port.close()
    raise RoomError("Node A isn't ready over USB (it needs the wired firmware). " + ("; ".join(tried) or "No boards found"))


@contextmanager
def exclusive():
    with LOCK.open("w") as f:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RoomError("Another room command is still running. Wait for it to finish, then try again.")
        yield


def stop_old_loop():
    """Stop the laptop loop used before Node B could repeat commands by itself."""
    subprocess.run(["systemctl", "--user", "stop", "room-ac-loop"], capture_output=True, timeout=45)


def start(left=None, right=None, connect=connect, wait=8):
    """Save a command on Node A, which repeats it without the laptop. A side left as None keeps its setting."""
    left, right = setting(left), setting(right)
    if left is None and right is None:
        raise RoomError("Choose a setting for at least one side")
    with connect() as node:
        now = node.auto()
        left = now["left"] if left is None else left
        right = now["right"] if right is None else right
        node.start_auto(left, right)
        end = time.monotonic() + wait
        while True:
            time.sleep(1)
            st = node.auto()
            if ((left is None or st["acks"]) and (right is None or st["sent"] >= 2)) or time.monotonic() > end:
                break
        out = report(st, node.duty())
    out["ok"] = (st["left"], st["right"]) == (left, right) and bool(
        (left is None or st["acks"]) and (right is None or st["sent"]))
    out["note"] = ("Saved on Node A: it repeats without the laptop and resumes at power-up, until a new command, stop, "
                   "or holding A's PRG button for 2 s. left_lora_acks: Node B's radio got the setting. right_ir_sent: "
                   "Node A's code ran. Neither proves IR light or that an AC responded.")
    return out


def report(st, duty):
    say = lambda v: "silent" if v is None else label(v)
    return dict(sending=st["left"] is not None or st["right"] is not None, left=say(st["left"]), right=say(st["right"]),
                left_lora_acks=st["acks"], right_ir_sent=st["sent"], lora_airtime_used_percent=duty)


def locked_start(left, right):
    stop_old_loop()
    with exclusive():
        return start(left, right)


def stop():
    stop_old_loop()
    with exclusive(), connect() as node:
        reply = node.ask("AUTO STOP")
        if reply != "AUTO STOPPED":
            raise RoomError(f"Stopped for now, but A may resume at power-up: {reply}")
        return report(node.auto(), node.duty())


def status():
    with exclusive(), connect() as node:
        return report(node.auto(), node.duty())


# ------------------------------------------------------------------ teach a dumb IR device
# From Shreyas's Wormhole teach_mcp/server.py, rewritten for A's one-line console (needs the
# polyglot_ac_wired_ir firmware). Learned buttons persist in devices.json next to this file
# and become MCP tools named <device>__<button>.
DEVICES = Path(__file__).with_name("devices.json")
LORA_TEXT_MAX = 46   # "IR <PROTO> <0xHEX> <bits>" must fit one LoRa TEXT


def slug(s):
    return re.sub(r"[^a-z0-9]+", "_", str(s).lower()).strip("_") or "x"


def load_devices():
    return json.loads(DEVICES.read_text()) if DEVICES.exists() else {}


def save_devices(d):
    tmp = DEVICES.with_suffix(".tmp")
    tmp.write_text(json.dumps(d, indent=2))
    tmp.replace(DEVICES)


IRRX = re.compile(r"IRRX (\d+) (?:NONE|(\S+) (0x[0-9A-Fa-f]+) (\d+))")


def last_press(node):
    reply = node.ask("IRRX?")
    m = IRRX.fullmatch(reply)
    if not m:
        raise RoomError(f"Node A needs the IR bridge firmware (polyglot_ac_wired_ir); it said: {reply}")
    n, proto, hexcode, bits = m.groups()
    return int(n), (proto, hexcode, int(bits)) if proto else None


RAW_KHZ = 38       # the receiver can't measure the carrier; most remotes use 36-40 kHz
RAW_PER_LINE = 24


def read_raw(node, n, total):
    """Raw timings (us) of press n, for remotes the decoder doesn't know."""
    out = []
    while len(out) < total:
        reply = node.ask(f"IRRAW? {len(out)}")
        m = re.fullmatch(r"IRRAW (\d+) (\d+) (\d+) ?([\d,]*)", reply)
        if not m or int(m[1]) != n or int(m[2]) != total or int(m[3]) != len(out) or not m[4]:
            raise RoomError(f"raw read failed (a new press may have replaced it): {reply}")
        out += [int(v) for v in m[4].split(",")]
    return out


def wait_press(timeout=20.0, connect=connect):
    """Wait for the next remote press seen by Node A's receiver. Returns (press, note)."""
    timeout = max(1.0, min(float(timeout), 120.0))
    with exclusive(), connect() as node:
        busy = node.auto()
        note = ("Node A is still repeating an AC command, so its receiver is muted for 0.5 s after each "
                "of its own sends; stop_room_ac first if presses are missed.") if (
                busy["left"] is not None or busy["right"] is not None) else ""
        start_n, _ = last_press(node)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            time.sleep(.3)
            n, press = last_press(node)
            if n != start_n and press:
                if press[0] == "UNKNOWN":   # not a known protocol: keep the raw timings
                    press = press + (read_raw(node, n, press[2]),)
                return press, note
        return None, note


def press_button(device, button, via="local", connect=connect):
    d = {slug(k): v for k, v in load_devices().items()}.get(slug(device))
    if not d:
        raise RoomError(f"unknown device {device!r}. Known: {', '.join(load_devices()) or 'none'}")
    b = {slug(k): v for k, v in d.items()}.get(slug(button))
    if not b:
        raise RoomError(f"{device!r} has no button {button!r}. Known: {', '.join(d)}")
    if b.get("raw"):
        if via == "remote":
            raise RoomError("raw codes (unknown protocols) are too long for LoRa; use via='local' (Node A's LED)")
        raw, khz = b["raw"], b.get("khz", RAW_KHZ)
        with exclusive(), connect() as node:
            for i in range(0, len(raw), RAW_PER_LINE):
                reply = node.ask(f"IRBUF {i} " + ",".join(map(str, raw[i:i + RAW_PER_LINE])))
                if reply != f"IRBUF OK {min(i + RAW_PER_LINE, len(raw))}":
                    raise RoomError(f"Node A didn't take the raw code: {reply}")
            for _ in range(8):
                reply = node.ask(f"IR SENDRAW {len(raw)} {khz}")
                if not reply.startswith("IRTX BUSY"):
                    break
                time.sleep(.25)
        return dict(ok=reply.startswith("IRTX OK"), reply=reply, sent=f"RAW {len(raw)} timings @ {khz} kHz", via=via,
                    note="Node A's LED sent it. Nothing confirms the device reacted.")
    spec = f"{b['proto']} {b['hex']} {b['bits']}"
    if via == "remote" and len("IR " + spec) > LORA_TEXT_MAX:
        raise RoomError(f"this code is too long for one LoRa message ({len('IR ' + spec)} > {LORA_TEXT_MAX} chars); use via='local'")
    with exclusive(), connect() as node:
        for _ in range(8):   # BUSY = an AC repeat holds the LED for ~0.2 s of each second
            reply = node.ask(f"IR {'REMOTE' if via == 'remote' else 'SEND'} {spec}")
            if not reply.startswith("IRTX BUSY"):
                break
            time.sleep(.25)
    ok = reply.startswith("IRTX OK") or reply.startswith("IRTX QUEUED")
    return dict(ok=ok, reply=reply, sent=spec, via=via,
                note=("Queued on LoRa; Node B replays it on its LED. Nothing confirms the device reacted."
                      if via == "remote" else "Node A's LED sent it. Nothing confirms the device reacted."))


def serve():
    from mcp.server.fastmcp import FastMCP
    server = FastMCP("room-ac", instructions=(
        "Controls two ACs. RIGHT = Node A, wired to the laptop by USB. LEFT = Node B, reached only by LoRa from A. "
        "Never use Bluetooth. "
        "'Turn on all the ACs' = left on, right on (cool 24C). 'Turn off all' = both off. "
        "A 'cold' side = 17 and a 'warm' side = 25, both in cooling mode, not heating. "
        "If only one side is mentioned, leave the other as 'leave'. Use an exact temperature if one is given. "
        "One set_room_ac call handles both sides. Each command keeps repeating until the next command or "
        "stop_room_ac; a side left as 'leave' keeps what it was doing. Call stop_room_ac when the person says stop. "
        "Node A keeps going after it is unplugged from the laptop, as soon as it has power again. "
        "Tell the person that it is still repeating, and report each side separately. "
        "Never say an AC changed unless the person confirms it; the boards cannot sense the ACs."))

    async def guarded(work, *args):
        try:
            return await asyncio.to_thread(work, *args)
        except RoomError as e:
            return dict(ok=False, error=str(e))

    @server.tool()
    async def set_room_ac(left: str = "leave", right: str = "leave") -> dict:
        """Set the left (Node B) and/or right (Node A) AC. Each side takes '17' to '30', 'on' (cool 24C),
        'off' or 'leave'. Cold = 17, warm = 25. Node A saves this and repeats it every second, even without
        the laptop and after a power cut, until the next command or stop_room_ac."""
        return await guarded(locked_start, left, right)

    @server.tool()
    async def stop_room_ac() -> dict:
        """Stop sending on both sides. This doesn't turn off an AC."""
        return await guarded(stop)

    @server.tool()
    async def room_ac_status() -> dict:
        """Read what each side is sending, with counts and any error. Sends no AC command."""
        return await guarded(status)

    from mcp.server.fastmcp import Context

    def register(device, button):
        name = f"{slug(device)}__{slug(button)}"

        async def press(via: str = "local") -> dict:
            return await guarded(press_button, device, button, via)

        try:
            server.remove_tool(name)
        except Exception:
            pass
        server.add_tool(press, name=name, description=(
            f"Press '{button}' on the '{device}' (a learned IR device). via='local' sends from Node A's LED; "
            f"via='remote' carries it over LoRa and Node B's LED sends it."))
        return name

    async def changed(ctx):
        try:
            await ctx.session.send_tool_list_changed()
        except Exception:
            pass

    for dev, buttons in load_devices().items():
        for b in buttons:
            register(dev, b)

    @server.tool()
    async def capture_ir(timeout: float = 20.0) -> dict:
        """Wait for ONE press on any IR remote aimed at Node A's receiver and report its protocol and
        code. Saves nothing. Ask the person to press the button right after calling this."""
        res = await guarded(wait_press, timeout)
        if isinstance(res, dict):
            return res
        press, note = res
        if not press:
            return dict(ok=False, error="nothing received: aim the remote at Node A's receiver and press again", note=note)
        if press[0] == "UNKNOWN":
            return dict(ok=True, protocol="UNKNOWN (raw)", hash=press[1], timings=press[2], raw=press[3],
                        note=(note + " Unknown protocol: kept as raw timings, replayable from Node A only.").strip())
        return dict(ok=True, protocol=press[0], hex=press[1], bits=press[2], note=note)

    @server.tool()
    async def learn_button(device: str, button: str, ctx: Context, timeout: float = 20.0) -> dict:
        """Teach one button of a dumb IR device. Tell the person which button to press, call this, and
        the next press on Node A's receiver is saved as `button` of `device` and becomes a new tool
        `<device>__<button>`. Use descriptive names (device 'bedroom fan', button 'speed up')."""
        res = await guarded(wait_press, timeout)
        if isinstance(res, dict):
            return res
        press, note = res
        if not press:
            return dict(ok=False, error="nothing received: aim the remote at Node A's receiver and try again", note=note)
        db = load_devices()
        if press[0] == "UNKNOWN":
            db.setdefault(device, {})[button] = dict(proto="RAW", hex=press[1], bits=press[2], raw=press[3], khz=RAW_KHZ)
        else:
            db.setdefault(device, {})[button] = dict(proto=press[0], hex=press[1], bits=press[2])
        save_devices(db)
        name = register(device, button)
        await changed(ctx)
        fits = press[0] != "UNKNOWN" and len(f"IR {press[0]} {press[1]} {press[2]}") <= LORA_TEXT_MAX
        learned = f"RAW {press[2]} timings" if press[0] == "UNKNOWN" else f"{press[0]} {press[1]} {press[2]}"
        return dict(ok=True, learned=learned, tool=name, remote_ok=fits, note=note)

    @server.tool()
    async def list_devices() -> dict:
        """List every learned IR device and its buttons."""
        return dict(devices={d: {b: f"{v['proto']} {v['hex']} {v['bits']}" for b, v in bs.items()}
                             for d, bs in load_devices().items()})

    @server.tool()
    async def send_button(device: str, button: str, via: str = "local") -> dict:
        """Press a learned button. via='local' (Node A's LED) or 'remote' (over LoRa, Node B's LED)."""
        return await guarded(press_button, device, button, via)

    @server.tool()
    async def forget_device(device: str, ctx: Context) -> dict:
        """Delete a learned device and its tools."""
        db = load_devices()
        key = next((k for k in db if slug(k) == slug(device)), None)
        if key is None:
            return dict(ok=False, error=f"unknown device {device!r}")
        for b in db.pop(key):
            try:
                server.remove_tool(f"{slug(key)}__{slug(b)}")
            except Exception:
                pass
        save_devices(db)
        await changed(ctx)
        return dict(ok=True, forgot=key)

    server.run()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="op", required=True)
    s = sub.add_parser("set")
    s.add_argument("--left"), s.add_argument("--right")
    for name in ("stop", "status", "mcp"):
        sub.add_parser(name)
    a = p.parse_args()
    if a.op == "mcp":
        return serve()
    try:
        out = locked_start(a.left, a.right) if a.op == "set" else stop() if a.op == "stop" else status()
    except RoomError as e:
        raise SystemExit(f"ERROR: {e}")
    print(json.dumps(out, indent=1))
    if out.get("ok") is False:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
