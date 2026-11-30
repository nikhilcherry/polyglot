#!/usr/bin/env python
"""Export the RAM log of a standalone board over USB serial and feed it to the normal analysis.

  python tools/outdoor_test/import_dump.py capture --port COM5 --out A.dump
  python tools/outdoor_test/import_dump.py capture --port COM4 --out B.dump
  python tools/outdoor_test/import_dump.py convert --a A.dump --b B.dump --scenario B \
        --segments B-5m:5 B-10m:10 B-20m:20
  python tools/outdoor_test/export_report.py <test_id printed by convert>

What the device keeps: a volatile RAM ring (storage=RAM, persisted=0). It is lost at reset or
power-off, and when it wraps the oldest rows are overwritten (the dump header says how many). Nothing
here claims otherwise; if the board lost power before export, there is nothing to export.

The device has NO wall clock. The dump header carries the board's uptime at export; the PC receive time
of that header anchors every row:  host_time(row) = host_time(header) - (uptime - row_ms). That is
accurate to the serial latency (milliseconds) if the board did not reset since the rows were logged.
Checkpoint boundaries come from the MARK rows (a short PRG click while armed): the 1st mark starts the
1st segment, the 2nd ends it, the 3rd starts the next ... Distances come from your notebook via --segments.

`capture` only sends /dump. The board refuses to dump while it is armed.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import boards  # noqa: E402
import ftlog  # noqa: E402
import session  # noqa: E402

DEFAULT_DATA_ROOT = HERE.parents[1] / "data" / "outdoor"


# ---- capture ----------------------------------------------------------------------------------

def capture(port: str, out: Path, timeout_s: float = 90.0, open_fn=None, clock=time.time) -> dict:
    """Sends /dump and records every line with the PC time until 'FD end' or the timeout."""
    open_fn = open_fn or boards.open_serial
    ser = open_fn(port)
    lines: List[Tuple[float, str]] = []
    buf = b""
    state = {"complete": False, "error": None}
    try:
        try:
            ser.reset_input_buffer()
        except Exception:  # noqa: BLE001
            pass
        ser.write(b"\n/dump\n")
        deadline = clock() + timeout_s
        while clock() < deadline and not state["complete"]:
            chunk = ser.read(2048)
            if not chunk:
                continue
            now = clock()
            buf += chunk
            *parts, buf = buf.split(b"\n")
            for raw in parts:
                text = raw.decode(errors="replace").strip()
                if text.startswith(("FD ", "FT,")):
                    lines.append((now, text))
                if text.startswith("FD end"):
                    state["complete"] = True
                if text.startswith("FD error"):
                    state["error"] = text
                    state["complete"] = True
    finally:
        ser.close()
    out.parent.mkdir(parents=True, exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as fh:
        for ts, text in lines:
            fh.write(f"{ts:.6f}\t{text}\n")
    return {"lines": len(lines), "complete": state["complete"] and state["error"] is None, "error": state["error"]}


# ---- parsing ----------------------------------------------------------------------------------

def parse_capture(path: Path) -> dict:
    """Reads a capture. Returns header, rows [(board_ms, line)], end, problems."""
    header = None
    begin_ts = None
    end = None
    rows: List[Tuple[int, str]] = []
    problems: List[str] = []
    inside = False
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        ts_s, sep, text = raw.partition("\t")
        if not sep:
            continue
        try:
            ts = float(ts_s)
        except ValueError:
            continue
        if text.startswith("FD error"):
            problems.append(text)
        elif text.startswith("FD begin"):
            header = ftlog.parse_kv(text.replace("FD begin", "FD", 1), "FD")
            begin_ts = ts
            inside = True
        elif text.startswith("FD end"):
            end = ftlog.parse_kv(text.replace("FD end", "FD", 1), "FD")
            inside = False
        elif inside and text.startswith("FT,"):
            row = ftlog.parse_ft(text)
            if row is None:
                problems.append(f"unparseable row: {text[:60]}")
            else:
                rows.append((row.board_ms, text))
    if header is None:
        problems.append("no 'FD begin' header: not a dump, or the board refused (armed?)")
    if end is None and header is not None:
        problems.append("no 'FD end': the capture is incomplete")
    elif end is not None and header is not None:
        if ftlog.to_int(end.get("rows")) != len(rows):
            problems.append(f"row count mismatch: end says {end.get('rows')}, parsed {len(rows)}")
        if ftlog.to_int(end.get("skipped")):
            problems.append(f"{end.get('skipped')} event(s) happened during the export and were not logged")
    if header is not None and ftlog.to_int(header.get("overwritten")):
        problems.append(f"the ring wrapped: {header.get('overwritten')} oldest row(s) were overwritten")
    return {"header": header, "begin_host_ts": begin_ts, "rows": rows, "end": end, "problems": problems}


def anchor(host_begin: float, uptime_ms: int, board_ms: int) -> float:
    return host_begin - (uptime_ms - board_ms) / 1000.0


# ---- convert ------------------------------------------------------------------------------------

def parse_segments(specs: List[str], scenario: str) -> List[dict]:
    out = []
    for spec in specs:
        m = re.fullmatch(r"([^:]+):([0-9.]+)(?::(\w+))?", spec)
        if not m:
            raise ValueError(f"bad segment {spec!r}; use ID:DISTANCE_M[:CONDITION]")
        out.append({"segment_id": m.group(1), "distance_m": float(m.group(2)), "condition": m.group(3) or "LOS",
                    "scenario": scenario})
    return out


def convert(a_path: Path, b_path: Path, data_root: Path, scenario: str, segments: List[dict],
            marks_from: str = "A", test_id: Optional[str] = None) -> dict:
    caps = {"A": parse_capture(a_path), "B": parse_capture(b_path)}
    for role, c in caps.items():
        if c["header"] is None:
            raise ValueError(f"node {role}: {'; '.join(c['problems'])}")
    test_id = test_id or session.new_test_id(scenario)
    raw = data_root / "raw" / test_id
    raw.mkdir(parents=True, exist_ok=True)

    nodes_ids = {}
    host_times: Dict[str, List[Tuple[float, str]]] = {"A": [], "B": []}
    marks: List[float] = []
    for role, c in caps.items():
        h = c["header"]
        nodes_ids[role] = (h.get("node") or "").upper()
        uptime = ftlog.to_int(h.get("uptime_ms"))
        if uptime is None:
            raise ValueError(f"node {role}: header has no uptime_ms")
        for board_ms, text in c["rows"]:
            ts = anchor(c["begin_host_ts"], uptime, board_ms)
            host_times[role].append((ts, text))
            row = ftlog.parse_ft(text)
            if role == marks_from and row is not None and row.kind == "STATE" and row.status == "MARK":
                marks.append(ts)
        with open(raw / f"{role}.log", "w", encoding="utf-8", newline="\n") as fh:
            for ts, text in host_times[role]:
                fh.write(f"{ts:.6f}\t{text}\n")

    # Segment markers: marks alternate start / end.
    problems: List[str] = []
    recs = []
    pairs = len(marks) // 2
    if len(marks) % 2:
        problems.append(f"odd number of MARK clicks ({len(marks)}): the last segment has no end mark and is dropped")
    if pairs != len(segments):
        problems.append(f"{pairs} complete mark pair(s) but {len(segments)} segment(s) given; using the first "
                        f"{min(pairs, len(segments))}")
    for i in range(min(pairs, len(segments))):
        s = segments[i]
        t0, t1 = marks[2 * i], marks[2 * i + 1]
        recs.append({"type": "segment_start", "t": t0, "segment_id": s["segment_id"], "scenario": scenario,
                     "label": s["segment_id"], "condition": s["condition"], "movement": "stationary",
                     "dwell_s": t1 - t0, "distance_m": s["distance_m"], "planned_distance_m": s["distance_m"],
                     "orientation": "UNKNOWN", "condition_note": "from standalone MARK clicks"})
        recs.append({"type": "segment_end", "t": t1, "segment_id": s["segment_id"], "aborted": False})
    with open(raw / "markers.jsonl", "w", encoding="utf-8", newline="\n") as fh:
        for r in recs:
            fh.write(json.dumps(r) + "\n")

    for role, c in caps.items():
        problems += [f"node {role}: {p}" for p in c["problems"]]
    meta = session.normalise_metadata({
        "test_id": test_id, "scenario": scenario, "scenario_title": "STANDALONE run (RAM log exported over USB)",
        "status": "imported", "nodes_ids": nodes_ids, "standalone": True,
        "dump_info": {
            "storage": "RAM (volatile; persisted=0)",
            "time_base": "reconstructed from board uptime at export; the device has no wall clock",
            "headers": {r: c["header"] for r, c in caps.items()},
            "problems": problems,
        },
        "notes": "Checkpoint boundaries come from MARK clicks; distances were supplied by the operator.",
    })
    (raw / "meta.json").write_text(json.dumps(meta, indent=2, sort_keys=True), encoding="utf-8")
    return {"test_id": test_id, "raw_dir": raw, "segments": len(recs) // 2, "problems": problems}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("capture", help="send /dump to one board and save the output")
    c.add_argument("--port", required=True)
    c.add_argument("--out", required=True)
    c.add_argument("--timeout", type=float, default=90.0)
    v = sub.add_parser("convert", help="turn two captures into a raw session folder")
    v.add_argument("--a", required=True)
    v.add_argument("--b", required=True)
    v.add_argument("--scenario", default="B")
    v.add_argument("--segments", nargs="+", default=[], help="ID:DISTANCE_M[:CONDITION] in the order of the MARK pairs")
    v.add_argument("--marks-from", choices=["A", "B"], default="A")
    v.add_argument("--data-root", default=str(DEFAULT_DATA_ROOT))
    args = ap.parse_args(argv)
    if args.cmd == "capture":
        res = capture(args.port, Path(args.out), args.timeout)
        print(res)
        return 0 if res["complete"] else 2
    try:
        res = convert(Path(args.a), Path(args.b), Path(args.data_root), args.scenario.upper(),
                      parse_segments(args.segments, args.scenario.upper()), args.marks_from)
    except ValueError as exc:
        print(f"error: {exc}")
        return 2
    print(f"test_id {res['test_id']}  ({res['segments']} segment(s))  raw: {res['raw_dir']}")
    for p in res["problems"]:
        print("  warning:", p)
    print(f"next: python tools/outdoor_test/export_report.py {res['test_id']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
