#!/usr/bin/env python
"""Turns the raw logs of one field test into structured data.

  python tools/outdoor_test/analyse.py <test_id> [--data-root data/outdoor]

Reads   data/outdoor/raw/<test_id>/{A.log,B.log,markers.jsonl,meta.json}
Writes  data/outdoor/processed/<test_id>/{events.csv, segments.csv, summary.json, sync.json}

Rules: nothing is invented. A value that was not measured is empty in the CSV and null in the
JSON, and the segment lists it under "missing". Each board's measurements are independent:
"A hears B" comes from A's RX rows, "B hears A" from B's RX rows; they are never assumed equal.

How the two boards' logs are joined
  1. By sequence number: a frame B sent (TX row at B, sender seq n) is matched with the RX row at
     A that names B as sender and seq n. That match gives delivery (PDR), loss and the per-frame
     RSSI/SNR, with no clock needed.
  2. By time: the boards' millis() clocks are unrelated. From the matched frames in BOTH directions
     a two-way estimate of the clock offset is made (sync.json). Rows get t_ref_ms = time on A's
     clock. The PC receive time is the coarse segment boundary (a few ms of USB jitter).
"""
from __future__ import annotations

import argparse
import bisect
import csv
import json
import math
import statistics
import sys
from collections import defaultdict
from datetime import datetime, timezone
from pathlib import Path
from typing import Dict, List, Optional

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import boards  # noqa: E402
import ftlog  # noqa: E402

DEFAULT_DATA_ROOT = HERE.parents[1] / "data" / "outdoor"
SEGMENT_GRACE_S = 1.5        # frames still in flight when a segment ends
MIN_SYNC_PAIRS = 3           # matched frames needed in EACH direction for a clock estimate

EVENT_COLUMNS = ["test_id", "host_utc", "host_epoch", "board_ms", "t_ref_ms", "role", "node_id", "peer_id",
                 "peer_source", "kind", "packet_type", "seq", "direction", "rssi_dbm", "snr_db", "tx_power_dbm",
                 "airtime_meas_us", "airtime_calc_us", "latency_ms", "status", "scenario", "condition",
                 "distance_m", "segment_id"]


# ---- small statistics ----------------------------------------------------------------------------

def percentile_nearest_rank(values: List[float], p: float) -> Optional[float]:
    """Nearest-rank percentile (same definition as tools/bench/analyse_p16.py). None if empty."""
    if not values:
        return None
    v = sorted(values)
    k = max(1, math.ceil(p / 100.0 * len(v)))
    return v[k - 1]


def describe(values: List[float]) -> dict:
    n = len(values)
    if n == 0:
        return {"n": 0, "mean": None, "median": None, "p95": None, "min": None, "max": None, "stdev": None}
    return {"n": n, "mean": statistics.fmean(values), "median": statistics.median(values),
            "p95": percentile_nearest_rank(values, 95), "min": min(values), "max": max(values),
            "stdev": statistics.stdev(values) if n > 1 else None}


def wilson_interval(successes: int, n: int, z: float = 1.96) -> Optional[List[float]]:
    """95% Wilson score interval for a proportion, as percentages. None when n == 0."""
    if n <= 0:
        return None
    p = successes / n
    denom = 1 + z * z / n
    centre = (p + z * z / (2 * n)) / denom
    half = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / denom
    return [100 * max(0.0, centre - half), 100 * min(1.0, centre + half)]


def rx_ok(status: str) -> bool:
    return status == "OK" or status.startswith("OK_")


# ---- loading -----------------------------------------------------------------------------------------

def read_raw_log(path: Path) -> List[tuple]:
    out = []
    if not path.exists():
        return out
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.rstrip("\n").rstrip("\r")
            ts, sep, text = line.partition("\t")
            if not sep:
                continue
            try:
                out.append((float(ts), text))
            except ValueError:
                continue
    return out


def read_markers(path: Path) -> List[dict]:
    out = []
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line:
                try:
                    out.append(json.loads(line))
                except json.JSONDecodeError:
                    pass
    return out


def build_segments(markers: List[dict]) -> List[dict]:
    segs: Dict[str, dict] = {}
    order: List[str] = []
    for m in markers:
        sid = m.get("segment_id")
        if m["type"] == "segment_start":
            segs[sid] = {"segment_id": sid, "scenario": m.get("scenario"), "label": m.get("label"),
                         "condition": m.get("condition"), "movement": m.get("movement", "stationary"),
                         "distance_m": m.get("distance_m"), "planned_distance_m": m.get("planned_distance_m"),
                         "distance_start_m": m.get("distance_start_m"), "distance_end_m": None,
                         "orientation": m.get("orientation"), "condition_note": m.get("condition_note", ""),
                         "dwell_s": m.get("dwell_s"), "t_start": m["t"], "t_end": None, "aborted": None, "notes": []}
            order.append(sid)
        elif sid in segs:
            if m["type"] == "segment_end":
                segs[sid]["t_end"] = m["t"]
                segs[sid]["aborted"] = bool(m.get("aborted"))
            elif m["type"] == "segment_detail":
                segs[sid]["distance_end_m"] = m.get("distance_end_m")
            elif m["type"] == "segment_note":
                segs[sid]["notes"].append(m.get("note"))
    out = [segs[s] for s in order]
    for s in out:
        if s["t_end"] is None:           # session died before the end marker
            s["t_end"] = s["t_start"]
            s["aborted"] = True
            s["incomplete_marker"] = True
        s["duration_s"] = s["t_end"] - s["t_start"]
    return out


def node_roles_for(meta: dict) -> Dict[str, str]:
    """node id -> role. Metadata first, then the repository's node table."""
    mapping = {v.upper(): k for k, v in (meta.get("nodes_ids") or {}).items()}
    for node, role in boards.read_known_nodes().items():
        mapping.setdefault(node, role)
    return mapping


# ---- clock synchronisation -----------------------------------------------------------------------------

def last_epochs(events: List[dict]) -> Dict[str, int]:
    last: Dict[str, int] = {}
    for e in events:
        last[e["role"]] = max(last.get(e["role"], 0), e["epoch"])
    return last


def estimate_sync(events: List[dict]) -> dict:
    """Two-way offset between A's and B's millis() clocks from frames matched by sequence number.
    Only the last boot epoch of each board is used (a reboot restarts millis())."""
    last = last_epochs(events)
    tx = {}
    for e in events:
        if e["direction"] == "TX" and e["status"] == "TX" and e["seq"] is not None and e["kind"] == "PKT"                 and e["epoch"] == last.get(e["role"]):
            tx[(e["role"], e["seq"])] = e
    d = {"A": [], "B": []}   # d[X] = (rx_ms at the other board) - (tx_ms at X), for frames X sent that were heard
    for e in events:
        if e["direction"] == "RX" and rx_ok(e["status"]) and e["seq"] is not None and e["epoch"] == last.get(e["role"]):
            src = "A" if e["role"] == "B" else "B"
            t = tx.get((src, e["seq"]))
            if t is not None:
                d[src].append(e["board_ms"] - t["board_ms"])
    out = {"pairs_A_to_B": len(d["A"]), "pairs_B_to_A": len(d["B"]), "offset_B_minus_A_ms": None,
           "one_way_floor_ms": None, "spread_ms": None, "status": "UNSYNCED"}
    if len(d["A"]) >= MIN_SYNC_PAIRS and len(d["B"]) >= MIN_SYNC_PAIRS:
        m_ab, m_ba = statistics.median(d["A"]), statistics.median(d["B"])

        def mad(v, m):
            return statistics.median([abs(x - m) for x in v])

        out.update({"offset_B_minus_A_ms": (m_ab - m_ba) / 2.0, "one_way_floor_ms": (m_ab + m_ba) / 2.0,
                    "spread_ms": max(mad(d["A"], m_ab), mad(d["B"], m_ba)), "status": "SYNCED"})
    return out


# ---- parsing both boards into events -----------------------------------------------------------------------

def load_events(raw_dir: Path, meta: dict, test_id: str) -> dict:
    node_role = node_roles_for(meta)
    role_node = {r: n for n, r in node_role.items()}
    events: List[dict] = []
    summaries: Dict[str, List[dict]] = {"A": [], "B": []}
    infos: Dict[str, dict] = {}
    unparsed = {"A": 0, "B": 0}
    resets: Dict[str, List[float]] = {"A": [], "B": []}

    for role in ("A", "B"):
        epoch = 0
        prev_ms = None
        for host_ts, text in read_raw_log(raw_dir / f"{role}.log"):
            if text.startswith("FT,"):
                row = ftlog.parse_ft(text)
                if row is None:
                    unparsed[role] += 1
                    continue
                if prev_ms is not None and row.board_ms + 1000 < prev_ms:
                    epoch += 1                       # millis() went backwards: the board rebooted
                    resets[role].append(host_ts)
                prev_ms = row.board_ms
                peer, source = row.peer, "logged" if row.peer else ""
                if peer is None and row.kind in ("PKT", "LINK", "STATE") and row.dir in ("TX", None):
                    other = role_node.get("B" if role == "A" else "A")
                    if other:
                        peer, source = other, "inferred_two_node"
                events.append({
                    "test_id": test_id, "host_epoch": host_ts, "board_ms": row.board_ms, "t_ref_ms": None,
                    "role": role, "node_id": row.node, "peer_id": peer, "peer_source": source, "kind": row.kind,
                    "packet_type": row.type, "seq": row.seq, "direction": row.dir, "rssi_dbm": row.rssi_dbm,
                    "snr_db": row.snr_db, "tx_power_dbm": row.tx_dbm, "airtime_meas_us": row.air_meas_us,
                    "airtime_calc_us": row.air_calc_us, "latency_ms": row.lat_ms, "status": row.status,
                    "scenario": None, "condition": None, "distance_m": None, "segment_id": None, "epoch": epoch})
            elif text.startswith("FS "):
                fs = ftlog.parse_fs(text)
                if fs is not None:
                    fs["_host"] = host_ts
                    summaries[role].append(fs)
            elif text.startswith("FI "):
                fi = ftlog.parse_fi(text)
                if fi is not None:
                    infos[role] = fi
    return {"events": events, "summaries": summaries, "infos": infos, "unparsed": unparsed, "resets": resets,
            "node_role": node_role}


def assign_segments(events: List[dict], segments: List[dict]) -> None:
    starts = [s["t_start"] for s in segments]
    for e in events:
        i = bisect.bisect_right(starts, e["host_epoch"]) - 1
        if i < 0:
            continue
        s = segments[i]
        if e["host_epoch"] <= s["t_end"] + SEGMENT_GRACE_S:
            e["segment_id"], e["scenario"], e["condition"] = s["segment_id"], s["scenario"], s["condition"]
            e["distance_m"] = s["distance_m"]


# ---- metrics per segment ------------------------------------------------------------------------------------

def role_nodes(events: List[dict]) -> Dict[str, Optional[str]]:
    nodes: Dict[str, Optional[str]] = {"A": None, "B": None}
    for e in events:
        if nodes.get(e["role"]) is None and e["node_id"]:
            nodes[e["role"]] = e["node_id"]
    return nodes


def directional_metrics(seg_events: List[dict], all_events: List[dict], tx_role: str, rx_role: str,
                        nodes: Optional[Dict[str, Optional[str]]] = None) -> dict:
    """Frames `tx_role` sent in the segment, and how many `rx_role` heard (matched by seq)."""
    nodes = nodes or role_nodes(all_events)
    sender = nodes.get(tx_role)
    heard = {e["seq"] for e in all_events
             if e["role"] == rx_role and e["direction"] == "RX" and rx_ok(e["status"]) and e["seq"] is not None
             and e["peer_id"] == sender}
    first_tx: Dict[int, dict] = {}
    attempts = 0
    for e in seg_events:
        if e["role"] == tx_role and e["direction"] == "TX" and e["kind"] == "PKT" and e["status"] in ("TX", "RETRY")                 and e["seq"] is not None:
            attempts += 1
            first_tx.setdefault(e["seq"], e)
    sent = len(first_tx)
    received = sum(1 for s in first_tx if s in heard)
    rx_rows = [e for e in seg_events if e["role"] == rx_role and e["direction"] == "RX" and e["peer_id"] == sender]
    ok_rows = [e for e in rx_rows if rx_ok(e["status"])]
    dups = sum(1 for e in rx_rows if e["status"] == "DUP")
    by_type = {}
    for t in ("PING", "PONG", "TEXT", "ACK"):
        s_t = [s for s, e in first_tx.items() if e["packet_type"] == t]
        by_type[t] = {"sent": len(s_t), "received": sum(1 for s in s_t if s in heard)}
    rssi = [e["rssi_dbm"] for e in ok_rows if e["rssi_dbm"] is not None]
    snr = [e["snr_db"] for e in ok_rows if e["snr_db"] is not None]
    pdr = 100.0 * received / sent if sent else None
    missing = []
    if sent == 0:
        missing.append(f"no frames transmitted by {tx_role} in this segment")
    if not rssi:
        missing.append(f"no RSSI samples at {rx_role}")
    return {
        "tx_role": tx_role, "rx_role": rx_role,
        "frames_sent": sent, "tx_attempts": attempts, "frames_received": received,
        "frames_lost": sent - received, "pdr_pct": pdr, "pdr_ci95_pct": wilson_interval(received, sent),
        "duplicates_at_rx": dups,
        "attempt_reception_ratio_pct": (100.0 * (len(ok_rows) + dups) / attempts) if attempts else None,
        "by_type": by_type, "rssi_dbm": describe(rssi), "snr_db": describe(snr), "missing": missing,
    }


def latency_metrics(seg_events: List[dict], role: str) -> dict:
    rtt = [e["latency_ms"] for e in seg_events
           if e["role"] == role and e["direction"] == "RX" and e["packet_type"] == "PONG" and e["latency_ms"] is not None]
    ack = [e["latency_ms"] for e in seg_events
           if e["role"] == role and e["direction"] == "TX" and e["status"] == "DELIVERED" and e["latency_ms"] is not None]
    failed = sum(1 for e in seg_events if e["role"] == role and e["direction"] == "TX" and e["packet_type"] == "TEXT"
                 and e["status"].startswith("DROPPED"))
    return {"ping_pong_rtt_ms": describe(rtt), "text_ack_ms": describe(ack), "text_failed": failed}


def tx_metrics(seg_events: List[dict], role: str, duration_s: float) -> dict:
    rows = [e for e in seg_events if e["role"] == role and e["direction"] == "TX" and e["status"] in ("TX", "RETRY")]
    powers = sorted({e["tx_power_dbm"] for e in rows if e["tx_power_dbm"] is not None})
    meas = sum(e["airtime_meas_us"] for e in rows if e["airtime_meas_us"] is not None)
    calc = sum(e["airtime_calc_us"] for e in rows if e["airtime_calc_us"] is not None)
    dur = duration_s * 1e6 if duration_s else 0
    return {"tx_frames": len(rows), "retransmissions": sum(1 for e in rows if e["status"] == "RETRY"),
            "tx_power_dbm_values": powers,
            "tx_power_dbm_mean": statistics.fmean([e["tx_power_dbm"] for e in rows if e["tx_power_dbm"] is not None])
            if any(e["tx_power_dbm"] is not None for e in rows) else None,
            "airtime_measured_ms": meas / 1000.0 if rows else None, "airtime_calculated_ms": calc / 1000.0 if rows else None,
            "airtime_share_pct_of_segment": (100.0 * meas / dur) if dur and rows else None,
            "gated_or_dropped": sum(1 for e in seg_events if e["role"] == role and e["direction"] == "TX"
                                    and (e["status"].startswith("DROPPED") or e["status"] == "GATED"))}


def rx_error_metrics(seg_events: List[dict], role: str) -> dict:
    mine = [e for e in seg_events if e["role"] == role and e["direction"] == "RX"]
    return {"crc_errors": sum(1 for e in mine if e["status"] == "CRC_ERR"),
            "header_errors": sum(1 for e in mine if e["status"] == "HDR_ERR"),
            "malformed": sum(1 for e in mine if e["status"].startswith("MALFORMED")),
            "duplicates": sum(1 for e in mine if e["status"] == "DUP"),
            "too_old": sum(1 for e in mine if e["status"] == "TOO_OLD")}


def link_metrics(seg_events: List[dict], summaries: List[dict], seg: dict, role: str) -> dict:
    """Connection tracking from LINK rows plus the firmware's own cumulative counters (FS lines)."""
    rows = [e for e in seg_events if e["role"] == role and e["kind"] == "LINK"]
    lost = sum(1 for e in rows if e["status"] == "LOST")
    connected = sum(1 for e in rows if e["status"] == "CONNECTED")
    inside = [s for s in summaries if seg["t_start"] <= s["_host"] <= seg["t_end"] + SEGMENT_GRACE_S]
    before = [s for s in summaries if s["_host"] < seg["t_start"]]
    out = {"link_lost_events": lost, "link_connected_events": connected, "fs_samples": len(inside),
           "quality_estimates": {}, "firmware_counters_delta": None, "max_duty_ppm": None}
    if inside:
        for s in inside:
            q = s.get("quality") or "?"
            out["quality_estimates"][q] = out["quality_estimates"].get(q, 0) + 1
        duty = [ftlog.to_int(s.get("duty_ppm")) for s in inside if ftlog.to_int(s.get("duty_ppm")) is not None]
        out["max_duty_ppm"] = max(duty) if duty else None
        first = before[-1] if before else inside[0]
        last = inside[-1]
        delta = {}
        for k in ("tx", "rx_ok", "rx_crc", "rx_hdr", "rx_bad", "rx_dup", "rx_missing", "loss_events", "reconnects", "outage_ms"):
            a, b = ftlog.to_int(first.get(k)), ftlog.to_int(last.get(k))
            delta[k] = (b - a) if a is not None and b is not None else None
        a, b = ftlog.to_float(first.get("air_total_ms")), ftlog.to_float(last.get("air_total_ms"))
        delta["air_ms"] = (b - a) if a is not None and b is not None else None
        out["firmware_counters_delta"] = delta
    return out


def analyse_segment(seg: dict, events: List[dict], summaries: Dict[str, List[dict]],
                    nodes: Optional[Dict[str, Optional[str]]] = None) -> dict:
    seg_events = [e for e in events if e["segment_id"] == seg["segment_id"]]
    out = dict(seg)
    out["directions"] = {
        "A_hears_B": directional_metrics(seg_events, events, "B", "A", nodes),
        "B_hears_A": directional_metrics(seg_events, events, "A", "B", nodes),
    }
    out["latency"] = {r: latency_metrics(seg_events, r) for r in ("A", "B")}
    out["tx"] = {r: tx_metrics(seg_events, r, seg["duration_s"]) for r in ("A", "B")}
    out["rx_errors"] = {r: rx_error_metrics(seg_events, r) for r in ("A", "B")}
    out["link"] = {r: link_metrics(seg_events, summaries[r], seg, r) for r in ("A", "B")}
    out["events_in_segment"] = len(seg_events)
    missing = []
    if seg["duration_s"] <= 0 or seg.get("incomplete_marker"):
        missing.append("segment has no valid end marker (session ended early)")
    if not seg_events:
        missing.append("no board rows fell inside this segment")
    for d in out["directions"].values():
        missing += d["missing"]
    for r in ("A", "B"):
        if out["latency"][r]["ping_pong_rtt_ms"]["n"] == 0 and out["latency"][r]["text_ack_ms"]["n"] == 0:
            missing.append(f"no latency samples at {r}")
    out["missing"] = missing
    return out


# ---- driver ----------------------------------------------------------------------------------------------------------

def analyse_data(raw_dir: Path, test_id: Optional[str] = None) -> dict:
    meta_path = raw_dir / "meta.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.exists() else {}
    test_id = test_id or meta.get("test_id") or raw_dir.name
    loaded = load_events(raw_dir, meta, test_id)
    events = loaded["events"]
    markers = read_markers(raw_dir / "markers.jsonl")
    segments = build_segments(markers)
    assign_segments(events, segments)
    sync = estimate_sync(events)
    if sync["status"] == "SYNCED":
        off = sync["offset_B_minus_A_ms"]
        last = last_epochs(events)
        for e in events:
            if e["epoch"] != last.get(e["role"]):
                continue
            e["t_ref_ms"] = e["board_ms"] if e["role"] == "A" else e["board_ms"] - off
    events.sort(key=lambda e: e["host_epoch"])
    nodes = role_nodes(events)
    seg_results = [analyse_segment(s, events, loaded["summaries"], nodes) for s in segments]

    in_seg = sum(1 for e in events if e["segment_id"])
    quality = {
        "rows_total": len(events), "rows_in_segments": in_seg, "rows_outside_segments": len(events) - in_seg,
        "unparsed_ft_lines": loaded["unparsed"], "board_reboots_detected": {r: len(v) for r, v in loaded["resets"].items()},
        "boards_with_no_rows": [r for r in ("A", "B") if not any(e["role"] == r for e in events)],
        "segments_without_end_marker": [s["segment_id"] for s in segments if s.get("incomplete_marker")],
        "clock_sync": sync,
    }
    return {"test_id": test_id, "meta": meta, "segments": seg_results, "data_quality": quality,
            "firmware_info": loaded["infos"], "events": events,
            "generated_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}


def _fmt(v):
    return "" if v is None else v


def write_outputs(result: dict, out_dir: Path) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    with open(out_dir / "events.csv", "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(EVENT_COLUMNS)
        for e in result["events"]:
            ts = datetime.fromtimestamp(e["host_epoch"], tz=timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"
            row = dict(e, host_utc=ts, host_epoch=f"{e['host_epoch']:.3f}", test_id=result["test_id"])
            if row["t_ref_ms"] is not None:
                row["t_ref_ms"] = f"{row['t_ref_ms']:.1f}"
            w.writerow([_fmt(row.get(c)) for c in EVENT_COLUMNS])

    seg_cols = ["test_id", "segment_id", "scenario", "condition", "orientation", "distance_m", "movement", "duration_s",
                "direction", "tx_role", "rx_role", "frames_sent", "frames_received", "frames_lost", "pdr_pct",
                "pdr_ci95_low", "pdr_ci95_high", "duplicates_at_rx", "rssi_n", "rssi_mean", "rssi_median", "rssi_min",
                "rssi_max", "snr_n", "snr_mean", "snr_median", "snr_min", "snr_max", "tx_power_dbm_mean",
                "rtt_n", "rtt_median_ms", "rtt_p95_ms", "rtt_max_ms", "text_ack_n", "text_ack_median_ms",
                "text_ack_p95_ms", "text_ack_max_ms", "text_failed", "crc_errors_at_rx", "missing"]
    with open(out_dir / "segments.csv", "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(seg_cols)
        for s in result["segments"]:
            for name, d in s["directions"].items():
                lat = s["latency"][d["tx_role"]]   # the sender measures round-trip/ACK latency of ITS frames
                ci = d["pdr_ci95_pct"] or [None, None]
                row = {
                    "test_id": result["test_id"], "segment_id": s["segment_id"], "scenario": s["scenario"],
                    "condition": s["condition"], "orientation": s["orientation"], "distance_m": s["distance_m"],
                    "movement": s["movement"], "duration_s": round(s["duration_s"], 1), "direction": name,
                    "tx_role": d["tx_role"], "rx_role": d["rx_role"], "frames_sent": d["frames_sent"],
                    "frames_received": d["frames_received"], "frames_lost": d["frames_lost"],
                    "pdr_pct": None if d["pdr_pct"] is None else round(d["pdr_pct"], 2),
                    "pdr_ci95_low": None if ci[0] is None else round(ci[0], 2),
                    "pdr_ci95_high": None if ci[1] is None else round(ci[1], 2),
                    "duplicates_at_rx": d["duplicates_at_rx"],
                    "rssi_n": d["rssi_dbm"]["n"], "rssi_mean": d["rssi_dbm"]["mean"], "rssi_median": d["rssi_dbm"]["median"],
                    "rssi_min": d["rssi_dbm"]["min"], "rssi_max": d["rssi_dbm"]["max"],
                    "snr_n": d["snr_db"]["n"], "snr_mean": d["snr_db"]["mean"], "snr_median": d["snr_db"]["median"],
                    "snr_min": d["snr_db"]["min"], "snr_max": d["snr_db"]["max"],
                    "tx_power_dbm_mean": s["tx"][d["tx_role"]]["tx_power_dbm_mean"],
                    "rtt_n": lat["ping_pong_rtt_ms"]["n"], "rtt_median_ms": lat["ping_pong_rtt_ms"]["median"],
                    "rtt_p95_ms": lat["ping_pong_rtt_ms"]["p95"], "rtt_max_ms": lat["ping_pong_rtt_ms"]["max"],
                    "text_ack_n": lat["text_ack_ms"]["n"], "text_ack_median_ms": lat["text_ack_ms"]["median"],
                    "text_ack_p95_ms": lat["text_ack_ms"]["p95"], "text_ack_max_ms": lat["text_ack_ms"]["max"],
                    "text_failed": lat["text_failed"], "crc_errors_at_rx": s["rx_errors"][d["rx_role"]]["crc_errors"],
                    "missing": "; ".join(d["missing"]),
                }
                w.writerow([_fmt(row[c]) if not isinstance(row[c], float) else round(row[c], 3) for c in seg_cols])

    summary = {k: v for k, v in result.items() if k != "events"}
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, default=str), encoding="utf-8")
    (out_dir / "sync.json").write_text(json.dumps(result["data_quality"]["clock_sync"], indent=2), encoding="utf-8")
    return out_dir


def analyse_test(data_root: Path, test_id: str) -> Path:
    raw = Path(data_root) / "raw" / test_id
    if not raw.is_dir():
        raise FileNotFoundError(f"no raw data at {raw}")
    result = analyse_data(raw, test_id)
    return write_outputs(result, Path(data_root) / "processed" / test_id)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("test_id")
    ap.add_argument("--data-root", default=str(DEFAULT_DATA_ROOT))
    args = ap.parse_args(argv)
    try:
        out = analyse_test(Path(args.data_root), args.test_id)
    except FileNotFoundError as exc:
        print(exc)
        return 2
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
