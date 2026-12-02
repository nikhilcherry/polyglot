"""Teach-a-device checks against a fake Node A console (IR bridge firmware). No hardware."""
from contextlib import contextmanager
import tempfile, pathlib
import room_ac as r

class Port:
    def __init__(s, presses=(), old=False, busy=0): s.out, s.log, s.n, s.presses, s.old, s.polls, s.busy = [], [], 0, list(presses), old, 0, busy
    def reset_input_buffer(s): s.out.clear()
    def readline(s): return s.out.pop(0) if s.out else b""
    def write(s, raw):
        c = raw.decode().strip(); s.log.append(c)
        if c == "AUTO?": rep = "AUTO A-1 B-1 SENT 0 ACK 0"
        elif c == "IRRX?" and s.old: rep = "INVALID COMMAND"
        elif c == "IRRX?":
            s.polls += 1
            if s.polls > 2 and s.presses: s.n += 1; s.last = s.presses.pop(0)
            rep = f"IRRX {s.n} {s.last}" if s.n else "IRRX 0 NONE"
        elif c.startswith("IRRAW? "):
            o = int(c.split()[1]); raw = getattr(s, "raw", []); rep = f"IRRAW {s.n} {len(raw)} {o} " + ",".join(map(str, raw[o:o+24]))
        elif c.startswith("IRBUF "):
            _, o, vals = c.split(" ", 2); s.buf = getattr(s, "buf", [])[:int(o)] + [int(v) for v in vals.split(",")]; rep = f"IRBUF OK {len(s.buf)}"
        elif c.startswith("IR SENDRAW "):
            n, k = map(int, c.split()[2:]); rep = f"IRTX OK RAW {n} {k}" if n == len(s.buf) else "IRTX ERROR"
        elif c.startswith("IR SEND ") and s.busy > 0: s.busy -= 1; rep = "IRTX BUSY " + c[8:]
        elif c.startswith("IR SEND "): rep = "IRTX OK " + c[8:]
        elif c.startswith("IR REMOTE "): rep = "IRTX QUEUED LORA " + c[10:]
        else: rep = "INVALID COMMAND"
        s.out.append(rep.encode() + b"\r\n")

class Clock:
    now = 0.0
    @classmethod
    def monotonic(c): c.now += .001; return c.now
    @classmethod
    def sleep(c, t): c.now += t
r.time = Clock
r.DEVICES = pathlib.Path(tempfile.mkdtemp()) / "devices.json"
r.LOCK = pathlib.Path(tempfile.mkdtemp()) / ".lock"

def via(p):
    @contextmanager
    def connect(): yield r.Wired(p)
    return connect

p = Port(["NEC 0x20DF10EF 32"])
press, note = r.wait_press(5, via(p)); assert press == ("NEC", "0x20DF10EF", 32) and not note
assert r.wait_press(2, via(Port()))[0] is None                         # nothing pressed -> None
try: r.wait_press(2, via(Port(old=True))); raise SystemExit("old firmware accepted")
except r.RoomError as e: assert "IR bridge firmware" in str(e)
r.save_devices({"Bedroom Fan": {"speed up": dict(proto="NEC", hex="0x20DF10EF", bits=32)},
                "AC": {"long": dict(proto="DAIKIN", hex="0x" + "11" * 35, bits=280)}})
p = Port(); out = r.press_button("bedroom fan", "Speed Up", "local", via(p))
assert out["ok"] and p.log[-1] == "IR SEND NEC 0x20DF10EF 32"
p = Port(); out = r.press_button("bedroom_fan", "speed_up", "remote", via(p))
assert out["ok"] and p.log[-1] == "IR REMOTE NEC 0x20DF10EF 32"
try: r.press_button("AC", "long", "remote", via(Port())); raise SystemExit("long code went to LoRa")
except r.RoomError as e: assert "too long" in str(e)
try: r.press_button("tv", "x", "local", via(Port())); raise SystemExit("unknown device")
except r.RoomError: pass
p = Port(busy=2); out = r.press_button("bedroom fan", "speed up", "local", via(p)); assert out["ok"] and p.log.count("IR SEND NEC 0x20DF10EF 32") == 3
assert r.slug("Bedroom Fan") + "__" + r.slug("speed up") == "bedroom_fan__speed_up"
raw = [9000 - i for i in range(57)]
p = Port(["UNKNOWN 0x1234ABCD 57"]); p.raw = raw
press, _ = r.wait_press(5, via(p)); assert press[0] == "UNKNOWN" and press[3] == raw and p.log.count("IRRAW? 0") == 1
db = r.load_devices(); db["mystery"] = {"on": dict(proto="RAW", hex="0x1234ABCD", bits=57, raw=raw, khz=38)}; r.save_devices(db)
p = Port(); out = r.press_button("mystery", "on", "local", via(p)); assert out["ok"] and p.buf == raw and p.log[-1] == "IR SENDRAW 57 38"
try: r.press_button("mystery", "on", "remote", via(Port())); raise SystemExit("raw went to LoRa")
except r.RoomError as e: assert "too long for LoRa" in str(e)
print("all teach checks passed")
