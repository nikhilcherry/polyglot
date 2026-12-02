"""Laptop-side checks against a fake Node A console. No hardware."""
from contextlib import contextmanager
import room_ac as r
assert not any(w in open(r.__file__).read().lower() for w in ("bleak", "gatt"))

class Port:
    def __init__(s, ack=True, save=True, old=False): s.out, s.log, s.l, s.r, s.sent, s.acks, s.ack, s.save, s.old = [], [], -1, -1, 0, 0, ack, save, old
    def reset_input_buffer(s): s.out.clear()
    def readline(s): return s.out.pop(0) if s.out else b""
    def write(s, raw):
        c = raw.decode().strip(); s.log.append(c)
        if s.old and c.startswith("AUTO"): rep = "INVALID COMMAND"
        elif c == "AUTO?":
            s.sent += s.l >= 0; s.acks += s.ack and s.r >= 0
            rep = f"AUTO A{s.l} B{s.r} SENT {s.sent} ACK {s.acks}"
        elif c == "AUTO STOP": s.l = s.r = -1; rep = "AUTO STOPPED"
        elif c.startswith("AUTO "):
            if not s.save: rep = "AUTO ERROR"
            else:
                s.l, s.r = (-1 if x == "-" else int(x) for x in c.split()[1:]); s.sent = s.acks = 0
                rep = f"AUTO SAVED A{s.l} B{s.r}"
        elif c == "DUTY?": rep = "DUTY 1000 OF 20000 PPM"
        else: rep = "INVALID COMMAND"
        s.out.append(rep.encode() + b"\r\n")

class Clock:
    now = 0.0
    @classmethod
    def monotonic(c): c.now += .001; return c.now
    @classmethod
    def sleep(c, t): c.now += t
r.time = Clock

def run(left, right, port=None, **kw):
    p = port or Port(**kw)
    @contextmanager
    def connect(): yield r.Wired(p)
    return r.start(left, right, connect), p

out, p = run("off", "off"); assert out["ok"] and "AUTO 0 0" in p.log and out["left"] == out["right"] == "OFF"
out, p = run("on", "on"); assert out["ok"] and "AUTO 24 24" in p.log
out, p = run("17", "25"); assert out["ok"] and "AUTO 25 17" in p.log   # left 17 = B, right 25 = A
out, p = run(None, "22", port=p); assert out["ok"] and p.log.count("AUTO 22 17") == 1   # left keeps 17
out, p = run(None, "25"); assert out["ok"] and "AUTO 25 -" in p.log
out, p = run("off", "off", ack=False); assert not out["ok"] and out["left_lora_acks"] == 0
for kw, text in ((dict(save=False), "did not save"), (dict(old=True), "matching firmware")):
    try: run("off", "off", **kw); raise SystemExit("expected an error")
    except r.RoomError as e: assert text in str(e)
for bad in ("16", "31", "abc"):
    try: r.setting(bad); raise SystemExit("accepted " + bad)
    except r.RoomError: pass
print("all standalone logic checks passed")
