"""SYNTHETIC field-test sessions for unit tests ONLY.

Everything produced here is made-up data with a known answer, written into a temporary
directory so the analysis code can be checked against numbers we control. It never touches
data/outdoor and must never be presented as a measurement.
"""
import json
from pathlib import Path

NODE = {"A": "C1E2B70C", "B": "C1E2B358"}
CLOCK_OFFSET_MS = {"A": 5_000, "B": 987_654}      # unrelated millis() clocks
PROP_MS = 3                                        # tx-event -> rx-event delay


class Synth:
    def __init__(self, root: Path, test_id="OT-SYNTH-0001", base=1_800_000_000.0):
        self.root = Path(root)
        self.test_id = test_id
        self.base = base
        self.raw = self.root / "raw" / test_id
        self.raw.mkdir(parents=True, exist_ok=True)
        self.logs = {"A": [], "B": []}
        self.markers = []
        self.seq = {"A": 100, "B": 40000}
        self.meta = {"test_id": test_id, "scenario": "B", "scenario_title": "SYNTHETIC",
                     "nodes_ids": dict(NODE), "status": "completed"}

    def ms(self, role, t):
        return int(t * 1000) + CLOCK_OFFSET_MS[role]

    def line(self, role, t, text):
        self.logs[role].append((self.base + t, text))

    def ft(self, role, t, peer, kind, typ, seq, direction, rssi, snr, txdbm, meas, calc, lat, status):
        def s(v):
            return "" if v is None else str(v)
        self.line(role, t, "FT,%d,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s" % (
            self.ms(role, t), NODE[role], s(peer), kind, s(typ), s(seq), s(direction), s(rssi), s(snr), s(txdbm),
            s(meas), s(calc), s(lat), status))

    def frame(self, sender, t, typ="PING", delivered=True, rssi=-80.0, snr=5.0, power=-3, seq=None, lat=None, retry=False):
        """One frame sent by `sender`; heard by the other board if delivered."""
        receiver = "B" if sender == "A" else "A"
        if seq is None:
            seq = self.seq[sender]
            self.seq[sender] += 1
        self.ft(sender, t, None, "PKT", typ, seq, "TX", None, None, power, 60000, 52000, None, "RETRY" if retry else "TX")
        if delivered:
            self.ft(receiver, t + PROP_MS / 1000.0, NODE[sender], "PKT", typ, seq, "RX", rssi, snr, None, None, None, lat, "OK")
        return seq

    def segment(self, sid, t0, t1, distance, cond="LOS", scenario="B"):
        self.markers.append({"type": "segment_start", "t": self.base + t0, "segment_id": sid, "scenario": scenario,
                             "label": sid, "condition": cond, "movement": "stationary", "dwell_s": t1 - t0,
                             "distance_m": distance, "planned_distance_m": distance, "orientation": "vertical"})
        self.markers.append({"type": "segment_end", "t": self.base + t1, "segment_id": sid, "aborted": False})

    def write(self):
        for role, rows in self.logs.items():
            with open(self.raw / f"{role}.log", "w", encoding="utf-8", newline="\n") as fh:
                for ts, text in sorted(rows, key=lambda r: r[0]):
                    fh.write(f"{ts:.6f}\t{text}\n")
        with open(self.raw / "markers.jsonl", "w", encoding="utf-8", newline="\n") as fh:
            for m in self.markers:
                fh.write(json.dumps(m) + "\n")
        (self.raw / "meta.json").write_text(json.dumps(self.meta), encoding="utf-8")
        return self.raw
