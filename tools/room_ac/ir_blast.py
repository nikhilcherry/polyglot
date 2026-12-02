"""Repeat a learned IR button every N ms over LoRa (Node B's LED) or from Node A's LED.
  ir_blast.py <device> <button> [--via remote|local] [--every 1000] [--seconds 60]
One USB connection for the whole run. Stop: systemctl --user stop ir-blast (or let it time out)."""
import argparse, json, time
import room_ac as r

p = argparse.ArgumentParser()
p.add_argument("device"), p.add_argument("button")
p.add_argument("--via", default="remote"), p.add_argument("--every", type=int, default=1000)
p.add_argument("--seconds", type=float, default=60)
a = p.parse_args()
d = {r.slug(k): v for k, v in r.load_devices().items()}[r.slug(a.device)]
b = {r.slug(k): v for k, v in d.items()}[r.slug(a.button)]
if b.get("raw"):
    raise SystemExit("raw codes: use send_button (local) for now")
cmd = f"IR {'REMOTE' if a.via == 'remote' else 'SEND'} {b['proto']} {b['hex']} {b['bits']}"
counts = {}
with r.exclusive(), r.connect() as node:
    end, nxt = time.monotonic() + a.seconds, time.monotonic()
    while time.monotonic() < end:
        reply = node.ask(cmd)
        key = " ".join(reply.split()[:3])
        counts[key] = counts.get(key, 0) + 1
        print(round(a.seconds - (end - time.monotonic()), 1), reply, flush=True)
        nxt += a.every / 1000
        time.sleep(max(0, nxt - time.monotonic()))
    print("DONE", json.dumps(counts), node.ask("DUTY?"), flush=True)
