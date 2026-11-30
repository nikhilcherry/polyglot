#!/usr/bin/env python
"""Builds the final report for one field test.

  python tools/outdoor_test/export_report.py <test_id> [--data-root data/outdoor]

Reads    data/outdoor/raw/<test_id>/            (recomputes the analysis, so the report is always current)
Writes   data/outdoor/processed/<test_id>/      events.csv, segments.csv, summary.json, sync.json
         data/outdoor/reports/<test_id>/        report.md, report.html, plots (*.png)

Missing measurements are printed as NO DATA. The report states results for the places and
conditions that were measured; it does not extrapolate a range.
"""
from __future__ import annotations

import argparse
import html
import sys
from pathlib import Path
from typing import Optional

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import analyse  # noqa: E402
import plots  # noqa: E402

DEFAULT_DATA_ROOT = HERE.parents[1] / "data" / "outdoor"
NO = "NO DATA"


def f(v, nd=1, unit="") -> str:
    if v is None:
        return NO
    if isinstance(v, float):
        return f"{v:.{nd}f}{unit}"
    return f"{v}{unit}"


def pdr_cell(d: dict) -> str:
    if d["pdr_pct"] is None:
        return NO
    lo, hi = d["pdr_ci95_pct"]
    return f"{d['pdr_pct']:.1f}% ({d['frames_received']}/{d['frames_sent']}; 95% CI {lo:.0f}-{hi:.0f}%)"


def stat_cell(m: dict, nd=1) -> str:
    if m["n"] == 0:
        return NO
    return f"{m['mean']:.{nd}f} [{m['min']:.{nd}f}..{m['max']:.{nd}f}] n={m['n']}"


def lat_cell(m: dict) -> str:
    if m["n"] == 0:
        return NO
    return f"{m['median']:.0f} / {m['p95']:.0f} / {m['max']:.0f} (n={m['n']})"


def md_table(header, rows) -> str:
    out = ["| " + " | ".join(header) + " |", "|" + "|".join("---" for _ in header) + "|"]
    for r in rows:
        out.append("| " + " | ".join(str(c) for c in r) + " |")
    return "\n".join(out)


def build_markdown(result: dict, plot_files) -> str:
    meta = result["meta"]
    dq = result["data_quality"]
    L = []
    L.append(f"# DriveLink outdoor field test - {result['test_id']}")
    L.append("")
    L.append(f"*Generated {result['generated_utc']} from the raw serial logs. Nothing in this report was typed in by hand; "
             f"anything that was not measured says `{NO}`.*")
    L.append("")
    L.append(f"- **Scenario:** {meta.get('scenario', '?')} - {meta.get('scenario_title', 'UNKNOWN')}")
    L.append(f"- **Session status:** {meta.get('status', 'UNKNOWN')} (started {meta.get('started_utc', 'UNKNOWN')}, "
             f"ended {meta.get('ended_utc', 'UNKNOWN')})")
    L.append(f"- **ARM confirmed by operator at:** {meta.get('arm_confirmed_utc', 'NOT RECORDED')}")
    L.append("")
    L.append("## 1. Validity and regulatory notice")
    L.append("")
    L.append("- These are measurements at the places and in the conditions listed below. They are **not** a range guarantee and "
             "must not be extrapolated.")
    L.append("- Successful testing does **not** show regulatory compliance. The Indian equipment-approval and possession-"
             "authorisation questions were open when this software was prepared (`docs/rf-regulatory-notes.md` section 7).")
    L.append("- The 2% firmware airtime cap and the 0 dBm *conducted* power ceiling are engineering limits, not proof of legal "
             "compliance. Antenna gain and radiated power are not known unless stated in section 2.")
    L.append("- Transmit power is programmed by the existing adaptive power control inside the approved range; the test never "
             "raised it.")
    L.append("")
    L.append("## 2. Setup")
    L.append("")
    rows = [(k, meta.get(k, "UNKNOWN")) for k in ("site", "operator", "weather", "temperature_c", "wind", "terrain", "distance_method")]
    L.append(md_table(["Item", "Value"], rows))
    L.append("")
    nrows = []
    for key, label in (("antenna_type", "Antenna type"), ("antenna_gain_dbi", "Antenna gain (dBi)"),
                       ("mounting_height_m", "Mounting height (m)"), ("orientation", "Orientation"),
                       ("cable_adapter", "Cable/adapter"), ("power_source", "Power source"), ("battery_status", "Battery status")):
        nrows.append((label, meta.get("nodes", {}).get("A", {}).get(key, "UNKNOWN"), meta.get("nodes", {}).get("B", {}).get(key, "UNKNOWN")))
    L.append(md_table(["Per node", "Node A", "Node B"], nrows))
    if meta.get("notes"):
        L.append("")
        L.append(f"Notes: {meta['notes']}")
    L.append("")
    fw = result["firmware_info"]
    if fw:
        L.append("Firmware / radio configuration reported by the boards (`FI` line):")
        L.append("")
        keys = ["fw", "field", "node", "freq_mhz", "bw_khz", "sf", "cr", "preamble", "crc", "tx_min", "tx_max",
                "duty_enf_permille", "max_packet"]
        L.append(md_table(["Key", "Node A", "Node B"], [(k, fw.get("A", {}).get(k, NO), fw.get("B", {}).get(k, NO)) for k in keys]))
    else:
        L.append(f"Firmware / radio configuration: {NO} (no FI line in the logs).")
    L.append("")

    L.append("## 3. Results per segment")
    L.append("")
    L.append("Each direction is measured by its **own** receiver: *A hears B* uses A's RX rows for frames B sent (matched by "
             "sequence number); *B hears A* the reverse. PDR counts distinct frames; a TEXT frame that was received after a "
             "retry counts as delivered. Latency is shown as median / P95 / max in ms. *Round trip* = PING to PONG at the "
             "pinging node; *ACK* = first transmission of a probe TEXT to its ACK.")
    L.append("")
    if not result["segments"]:
        L.append(f"No measurement segments were recorded: {NO}.")
    for s in result["segments"]:
        dist = f"{s['distance_m']:g} m" if s.get("distance_m") is not None else (
            f"{s['distance_start_m']} -> {s['distance_end_m']} m" if s.get("distance_start_m") is not None else "distance " + NO)
        L.append(f"### {s['segment_id']} - {s['label']}")
        L.append("")
        L.append(f"Distance {dist}; condition {s['condition']}; orientation {s.get('orientation') or 'UNKNOWN'}; "
                 f"duration {s['duration_s']:.0f} s{' (ABORTED)' if s.get('aborted') else ''}."
                 + (f" Note: {s['condition_note']}." if s.get("condition_note") else "")
                 + ("".join(f" Note: {n}." for n in s.get("notes", []))))
        L.append("")
        rows = []
        for name, label in (("A_hears_B", "A hears B"), ("B_hears_A", "B hears A")):
            d = s["directions"][name]
            sender = d["tx_role"]
            tx = s["tx"][sender]
            lat = s["latency"][sender]
            rows.append((label, pdr_cell(d), d["frames_lost"] if d["frames_sent"] else NO, stat_cell(d["rssi_dbm"]),
                         stat_cell(d["snr_db"]), f(tx["tx_power_dbm_mean"], 1) + (f" {tx['tx_power_dbm_values']}" if tx["tx_power_dbm_values"] else ""),
                         lat_cell(lat["ping_pong_rtt_ms"]), lat_cell(lat["text_ack_ms"])))
        L.append(md_table(["Direction", "PDR", "Lost", "RSSI dBm mean [min..max]", "SNR dB mean [min..max]",
                           "Sender TX dBm (conducted)", "Round trip ms", "ACK ms"], rows))
        L.append("")
        extra = []
        for r in ("A", "B"):
            e, t, lk = s["rx_errors"][r], s["tx"][r], s["link"][r]
            extra.append((r, e["crc_errors"], e["duplicates"], t["tx_frames"], t["retransmissions"],
                          f(t["airtime_measured_ms"], 1), f(t["airtime_share_pct_of_segment"], 3, "%"),
                          f(lk["max_duty_ppm"]), lk["link_lost_events"]))
        L.append(md_table(["Node", "CRC errors heard", "Duplicates heard", "Frames sent", "Retransmissions",
                           "Air time ms (measured)", "Air time share of segment", "Max limiter ppm", "Link-lost events"], extra))
        if s["missing"]:
            L.append("")
            L.append("Missing / not measured: " + "; ".join(dict.fromkeys(s["missing"])) + ".")
        L.append("")

    segs = [s for s in result["segments"] if s["directions"]["A_hears_B"]["rssi_dbm"]["n"] and s["directions"]["B_hears_A"]["rssi_dbm"]["n"]]
    L.append("## 4. Direction comparison")
    L.append("")
    if segs:
        rows = []
        for s in segs:
            a, b = s["directions"]["A_hears_B"], s["directions"]["B_hears_A"]
            rows.append((s["segment_id"], f(a["rssi_dbm"]["mean"], 1), f(b["rssi_dbm"]["mean"], 1),
                         f(a["rssi_dbm"]["mean"] - b["rssi_dbm"]["mean"], 1), f(a["snr_db"]["mean"], 1), f(b["snr_db"]["mean"], 1),
                         f(a["pdr_pct"], 1), f(b["pdr_pct"], 1)))
        L.append(md_table(["Segment", "RSSI A hears B", "RSSI B hears A", "Delta dB", "SNR A hears B", "SNR B hears A",
                           "PDR B->A %", "PDR A->B %"], rows))
    else:
        L.append(f"No segment has RSSI from both directions: {NO}.")
    L.append("")

    L.append("## 5. Plots")
    L.append("")
    if plot_files:
        for p, caption in plot_files:
            L.append(f"![{caption}]({p.name})")
            L.append("")
    else:
        L.append(f"No plot could be drawn from the available data ({NO}).")
        L.append("")

    L.append("## 6. Data quality")
    L.append("")
    sync = dq["clock_sync"]
    L.append(f"- Rows parsed: {dq['rows_total']} ({dq['rows_in_segments']} inside measurement segments, "
             f"{dq['rows_outside_segments']} outside - warm-up, walking between checkpoints).")
    L.append(f"- Unparseable FT lines: A {dq['unparsed_ft_lines']['A']}, B {dq['unparsed_ft_lines']['B']}.")
    L.append(f"- Board reboots detected during the session: A {dq['board_reboots_detected']['A']}, B {dq['board_reboots_detected']['B']}.")
    if sync["status"] == "SYNCED":
        L.append(f"- Clock offset B-A: {sync['offset_B_minus_A_ms']:.1f} ms from {sync['pairs_A_to_B']}+{sync['pairs_B_to_A']} matched "
                 f"frames, spread {sync['spread_ms']:.1f} ms. The estimate relies on the symmetry of the two directions.")
    else:
        L.append(f"- Clock offset B-A: UNSYNCED (needs at least {analyse.MIN_SYNC_PAIRS} matched frames each way; "
                 f"found {sync['pairs_A_to_B']} and {sync['pairs_B_to_A']}). Sequence-number matching was still used for delivery.")
    info = meta.get("dump_info")
    if info:
        L.append(f"- **Standalone run.** Source: {info['storage']}. Time base: {info['time_base']}.")
        for pr in info.get("problems", []):
            L.append(f"  - warning: {pr}")
    if dq["boards_with_no_rows"]:
        L.append(f"- **No rows at all from node(s) {', '.join(dq['boards_with_no_rows'])}.**")
    if dq["segments_without_end_marker"]:
        L.append(f"- Segments without an end marker: {', '.join(dq['segments_without_end_marker'])}.")
    L.append("")
    L.append("## 7. Limits of these results")
    L.append("")
    L.append("- Small sample sizes give wide confidence intervals; compare the intervals, not only the percentages.")
    L.append("- RSSI/SNR depend on antenna gain, height, orientation, ground and weather, none of which this software can "
             "verify. Only what was entered in section 2 is known.")
    L.append("- `PDR` here is frame delivery measured between the two boards, including ACK/PONG frames. It is not a statement "
             "about any vehicle application.")
    base = result["meta"].get("indoor_baseline")
    if base:
        ir = base["indoor_results"]
        L.append(f"- Indoor reference (not comparable without care): chat {ir['chat_delivered']}/{ir['chat_sent']} delivered, "
                 f"median latency {ir['chat_latency_median_ms'][0]}-{ir['chat_latency_median_ms'][1]} ms, "
                 f"RSSI about {ir['rssi_dbm']} dBm, SNR about {ir['snr_db']} dB.")
    L.append("")
    L.append("## 8. Exported data")
    L.append("")
    L.append(f"- `data/outdoor/raw/{result['test_id']}/` - raw logs with PC timestamps, markers, metadata")
    L.append(f"- `data/outdoor/processed/{result['test_id']}/events.csv` - every packet event")
    L.append(f"- `data/outdoor/processed/{result['test_id']}/segments.csv` - per segment and direction")
    L.append(f"- `data/outdoor/processed/{result['test_id']}/summary.json`, `sync.json`")
    L.append("")
    return "\n".join(L)


def markdown_to_html(md: str) -> str:
    """Tiny converter for the subset used above (headings, bullets, tables, images, paragraphs)."""
    out = ["<!doctype html><meta charset='utf-8'><title>DriveLink field test</title>",
           "<style>body{font-family:sans-serif;max-width:1100px;margin:2em auto;padding:0 1em}"
           "table{border-collapse:collapse;margin:.5em 0;font-size:.85em}td,th{border:1px solid #bbb;padding:3px 6px}"
           "th{background:#eee}img{max-width:100%}</style>"]
    lines = md.split("\n")
    i = 0

    def inline(t: str) -> str:
        t = html.escape(t)
        import re
        t = re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", t)
        t = re.sub(r"`(.+?)`", r"<code>\1</code>", t)
        t = re.sub(r"\*(.+?)\*", r"<i>\1</i>", t)
        return t

    while i < len(lines):
        ln = lines[i]
        if ln.startswith("|"):
            rows = []
            while i < len(lines) and lines[i].startswith("|"):
                rows.append([c.strip() for c in lines[i].strip().strip("|").split("|")])
                i += 1
            out.append("<table>")
            for j, r in enumerate(rows):
                if j == 1 and all(set(c) <= {"-"} for c in r):
                    continue
                tag = "th" if j == 0 else "td"
                out.append("<tr>" + "".join(f"<{tag}>{inline(c)}</{tag}>" for c in r) + "</tr>")
            out.append("</table>")
            continue
        if ln.startswith("!["):
            import re
            m = re.match(r"!\[(.*)\]\((.*)\)", ln)
            out.append(f"<p><img alt='{html.escape(m.group(1))}' src='{html.escape(m.group(2))}'></p>")
        elif ln.startswith("#"):
            n = len(ln) - len(ln.lstrip("#"))
            out.append(f"<h{n}>{inline(ln[n:].strip())}</h{n}>")
        elif ln.startswith("- "):
            out.append(f"<ul><li>{inline(ln[2:])}</li></ul>")
        elif ln.strip():
            out.append(f"<p>{inline(ln)}</p>")
        i += 1
    return "\n".join(out)


def export(data_root: Path, test_id: str) -> Path:
    data_root = Path(data_root)
    raw = data_root / "raw" / test_id
    if not raw.is_dir():
        raise FileNotFoundError(f"no raw data at {raw}")
    result = analyse.analyse_data(raw, test_id)
    analyse.write_outputs(result, data_root / "processed" / test_id)
    rep_dir = data_root / "reports" / test_id
    plot_files = plots.make_all(result, rep_dir)
    md = build_markdown(result, plot_files)
    (rep_dir / "report.md").write_text(md, encoding="utf-8")
    (rep_dir / "report.html").write_text(markdown_to_html(md), encoding="utf-8")
    return rep_dir / "report.md"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("test_id")
    ap.add_argument("--data-root", default=str(DEFAULT_DATA_ROOT))
    args = ap.parse_args(argv)
    try:
        print(f"wrote {export(Path(args.data_root), args.test_id)}")
    except FileNotFoundError as exc:
        print(exc)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
