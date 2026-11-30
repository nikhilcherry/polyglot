"""P1.6 reliability bench: drives both boards over USB serial and records everything.

Repeatable: the schedule is fixed and the message texts are deterministic. Every serial
line from both boards is stored with a PC timestamp (time.perf_counter, seconds), together
with every write the PC made. analyse_p16.py turns the JSON into the report.

Levels (run in this order, see LEVELS below):
  seq40     the P1.4 baseline pattern: 40 messages, one at a time, alternating A->B / B->A,
            lengths 1/10/23/46, 1.2 s apart. Directly comparable to the old 38/40.
  simN      N pairs: the PC writes a message to BOTH boards at the same instant (<1 ms
            apart), every `gap` seconds. The worst case for collisions.

Airtime budget: every TEXT and ACK costs airtime on top of PING/PONG (~1.4% charged).
The schedule is sized to stay inside the 2.0% enforced duty cycle over the rolling hour
(see the report). Do NOT run it twice within an hour, and do not reflash in between to
"reset" the on-board limiter: the regulation counts real airtime, not the limiter's view.

Usage:  python bench_p16.py COM7 COM4 out.json [--quick]
The script finds out which port is node A and which is B by itself (/stats).
"""
import json
import re
import sys
import threading
import time

import serial

LEVELS = [
    # name,     mode,     pairs/msgs, gap s, payload length(s)
    ("seq40",   "seq",    40,         1.2,   (1, 10, 23, 46)),
    ("sim4s",   "sim",    16,         4.0,   (12,)),
    ("sim2s",   "sim",    16,         2.0,   (12,)),
    ("sim1s",   "sim",    16,         1.0,   (12,)),
    ("sim0.5s", "sim",    16,         0.5,   (12,)),
    ("sim0.25s", "sim",   16,         0.25,  (12,)),
]
QUICK = [("smoke", "sim", 3, 3.0, (12,))]
WARMUP_S = 25        # link up, APC settled, first ping cycles done
DRAIN_S = 12         # after each level: retries finish (TEXT TTL is 10 s)


def open_port(name):
    s = serial.Serial()
    s.port = name
    s.baudrate = 115200
    s.timeout = 0.02
    s.dtr = False  # do not reset the ESP32 on open (auto-reset circuit)
    s.rts = False
    s.open()
    return s


class Board:
    def __init__(self, port):
        self.port = port
        self.ser = open_port(port)
        self.lines = []  # (pc_time, text)
        self.role = None
        self.lock = threading.Lock()
        self.alive = True
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        buf = b""
        while self.alive:
            chunk = self.ser.read(1024)
            if not chunk:
                continue
            now = time.perf_counter()
            buf += chunk
            *lines, buf = buf.split(b"\n")
            with self.lock:
                for raw in lines:
                    self.lines.append((now, raw.decode(errors="replace").rstrip("\r")))

    def write_line(self, text):
        t = time.perf_counter()
        self.ser.write((text + "\n").encode())
        return t


def text_for(src, level_idx, i, length):
    tag = f"{src}{level_idx}{i:03d}"  # e.g. A2007: unique per message
    body = (tag + "-" + "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOP")[:max(length, len(tag))]
    return body if length >= len(tag) else tag  # very short messages keep the full tag


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(1)
    ports, out = sys.argv[1:3], sys.argv[3]
    levels = QUICK if "--quick" in sys.argv else LEVELS
    boards = [Board(p) for p in ports]
    time.sleep(1.0)
    for b in boards:
        b.write_line("/stats")
    time.sleep(1.5)
    for b in boards:
        with b.lock:
            for _, l in b.lines:
                m = re.search(r"STATS node (\w)", l)
                if m:
                    b.role = m[1]
    by_role = {b.role: b for b in boards}
    if set(by_role) != {"A", "B"}:
        print("could not identify boards:", [b.role for b in boards])
        sys.exit(2)
    print(f"A = {by_role['A'].port}, B = {by_role['B'].port}; warm-up {WARMUP_S} s")
    time.sleep(WARMUP_S)

    writes = []  # dicts: level, src, text, t
    marks = []   # (level, start, end)
    for li, (name, mode, n, gap, lengths) in enumerate(levels):
        start = time.perf_counter()
        print(f"level {name}: {mode} x{n} gap {gap}s", flush=True)
        if mode == "seq":
            for i in range(n):
                src = "A" if i % 2 == 0 else "B"
                length = lengths[(i // 2) % len(lengths)]
                text = text_for(src, li, i, length)
                t = by_role[src].write_line(text)
                writes.append({"level": name, "src": src, "text": text, "t": t})
                time.sleep(gap)
        else:
            next_t = time.perf_counter()
            for i in range(n):
                length = lengths[i % len(lengths)]
                ta, tb = text_for("A", li, i, length), text_for("B", li, i, length)
                t1 = by_role["A"].write_line(ta)  # back to back: < 1 ms apart
                t2 = by_role["B"].write_line(tb)
                writes.append({"level": name, "src": "A", "text": ta, "t": t1})
                writes.append({"level": name, "src": "B", "text": tb, "t": t2})
                next_t += gap
                time.sleep(max(0.0, next_t - time.perf_counter()))
        time.sleep(DRAIN_S)
        for b in boards:
            b.write_line("/stats")
        time.sleep(1.0)
        marks.append({"level": name, "start": start, "end": time.perf_counter()})

    time.sleep(2.0)
    for b in boards:
        b.alive = False
    json.dump({"ports": {b.role: b.port for b in boards},
               "writes": writes,
               "marks": marks,
               "levels": [list(l[:4]) + [list(l[4])] for l in levels],
               "lines": {b.role: b.lines for b in boards}},
              open(out, "w"))
    print("saved", out, {b.role: len(b.lines) for b in boards})


if __name__ == "__main__":
    main()
