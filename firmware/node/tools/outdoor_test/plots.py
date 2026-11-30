"""Plots for a field test. Input is the dict returned by analyse.analyse_data().

A segment with no measurement is drawn as a marked "no data" tick, never as a zero or an
interpolated line. Every function returns the written path, or None if there was nothing to plot.
"""
from __future__ import annotations

from pathlib import Path
from typing import Callable, List, Optional, Tuple

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import matplotlib.ticker  # noqa: E402,F401

COLORS = {"A_hears_B": "#1f77b4", "B_hears_A": "#d95f02"}
LABELS = {"A_hears_B": "A hears B", "B_hears_A": "B hears A"}


def _distance_segments(result: dict) -> List[dict]:
    segs = [s for s in result["segments"] if s.get("distance_m") is not None and s.get("scenario") in ("A", "B", "E", "C")]
    return sorted(segs, key=lambda s: s["distance_m"])


def _save(fig, path: Path) -> Path:
    fig.tight_layout()
    fig.savefig(path, dpi=130)
    plt.close(fig)
    return path


def _metric_vs_distance(result: dict, out: Path, key: str, ylabel: str, title: str) -> Optional[Path]:
    segs = [s for s in _distance_segments(result) if s["scenario"] in ("A", "B")]
    if not segs:
        return None
    fig, ax = plt.subplots(figsize=(7.5, 4.5))
    nodata_x: List[float] = []
    plotted = False
    for name, color in COLORS.items():
        xs, ys, lo, hi = [], [], [], []
        for s in segs:
            m = s["directions"][name][key]
            if m["n"] == 0:
                nodata_x.append(s["distance_m"])
                continue
            xs.append(s["distance_m"])
            ys.append(m["mean"])
            lo.append(m["mean"] - m["min"])
            hi.append(m["max"] - m["mean"])
        if xs:
            plotted = True
            ax.errorbar(xs, ys, yerr=[lo, hi], marker="o", capsize=3, color=color, label=f"{LABELS[name]} (mean, min-max)")
    if not plotted and not nodata_x:
        plt.close(fig)
        return None
    if nodata_x:
        ymin = ax.get_ylim()[0] if plotted else 0
        ax.plot(sorted(set(nodata_x)), [ymin] * len(set(nodata_x)), "kx", label="no data")
    if min(s["distance_m"] for s in segs) > 0:
        ax.set_xscale("log")
        ax.set_xticks(sorted({s["distance_m"] for s in segs}))
        ax.get_xaxis().set_major_formatter(matplotlib.ticker.ScalarFormatter())
    ax.set_xlabel("distance between antennas (m)")
    ax.set_ylabel(ylabel)
    ax.set_title(title)
    ax.grid(True, alpha=0.3)
    ax.legend()
    return _save(fig, out)


def rssi_vs_distance(result: dict, out_dir: Path) -> Optional[Path]:
    return _metric_vs_distance(result, out_dir / "rssi_vs_distance.png", "rssi_dbm", "RSSI at receiver (dBm)",
                               "RSSI vs distance (each direction measured by its own receiver)")


def snr_vs_distance(result: dict, out_dir: Path) -> Optional[Path]:
    return _metric_vs_distance(result, out_dir / "snr_vs_distance.png", "snr_db", "SNR at receiver (dB)",
                               "SNR vs distance (each direction measured by its own receiver)")


def pdr_vs_distance(result: dict, out_dir: Path) -> Optional[Path]:
    segs = [s for s in _distance_segments(result) if s["scenario"] in ("A", "B")]
    if not segs:
        return None
    fig, ax = plt.subplots(figsize=(7.5, 4.5))
    any_pt = False
    for name, color in COLORS.items():
        xs, ys, lo, hi = [], [], [], []
        for s in segs:
            d = s["directions"][name]
            if d["pdr_pct"] is None:
                continue
            xs.append(s["distance_m"])
            ys.append(d["pdr_pct"])
            ci = d["pdr_ci95_pct"]
            lo.append(d["pdr_pct"] - ci[0])
            hi.append(ci[1] - d["pdr_pct"])
        if xs:
            any_pt = True
            ax.errorbar(xs, ys, yerr=[lo, hi], marker="o", capsize=3, color=color, label=f"{LABELS[name]} (95% CI)")
    if not any_pt:
        plt.close(fig)
        return None
    ax.set_ylim(-2, 102)
    if min(s["distance_m"] for s in segs) > 0:
        ax.set_xscale("log")
        ax.set_xticks(sorted({s["distance_m"] for s in segs}))
        ax.get_xaxis().set_major_formatter(matplotlib.ticker.ScalarFormatter())
    ax.set_xlabel("distance between antennas (m)")
    ax.set_ylabel("frames delivered (%)")
    ax.set_title("Packet delivery ratio vs distance (error bars: Wilson 95% interval)")
    ax.grid(True, alpha=0.3)
    ax.legend()
    return _save(fig, out_dir / "pdr_vs_distance.png")


def latency_vs_distance(result: dict, out_dir: Path) -> Optional[Path]:
    segs = [s for s in _distance_segments(result) if s["scenario"] in ("A", "B")]
    fig, ax = plt.subplots(figsize=(7.5, 4.5))
    any_pt = False
    styles = [("ping_pong_rtt_ms", "PING-PONG round trip", "-"), ("text_ack_ms", "TEXT first-TX to ACK", "--")]
    for role, color in (("A", COLORS["A_hears_B"]), ("B", COLORS["B_hears_A"])):
        for key, label, ls in styles:
            xs = [s["distance_m"] for s in segs if s["latency"][role][key]["n"] > 0]
            med = [s["latency"][role][key]["median"] for s in segs if s["latency"][role][key]["n"] > 0]
            p95 = [s["latency"][role][key]["p95"] for s in segs if s["latency"][role][key]["n"] > 0]
            if xs:
                any_pt = True
                ax.plot(xs, med, marker="o", ls=ls, color=color, label=f"node {role} {label} median")
                ax.plot(xs, p95, marker="^", ls=ls, color=color, alpha=0.45, label=f"node {role} {label} P95")
    if not any_pt:
        plt.close(fig)
        return None
    ax.set_xlabel("distance between antennas (m)")
    ax.set_ylabel("latency (ms)")
    ax.set_title("Latency vs distance (measured by the sending node)")
    ax.grid(True, alpha=0.3)
    ax.legend(fontsize=7)
    return _save(fig, out_dir / "latency_vs_distance.png")


def direction_comparison(result: dict, out_dir: Path) -> Optional[Path]:
    segs = _distance_segments(result)
    rows = []
    for s in segs:
        a = s["directions"]["A_hears_B"]["rssi_dbm"]["mean"]
        b = s["directions"]["B_hears_A"]["rssi_dbm"]["mean"]
        if a is not None and b is not None:
            rows.append((f"{s['segment_id']}", a - b))
    if not rows:
        return None
    fig, ax = plt.subplots(figsize=(7.5, 4.0))
    ax.bar([r[0] for r in rows], [r[1] for r in rows], color="#777777")
    ax.axhline(0, color="k", lw=0.8)
    ax.set_ylabel("RSSI(A hears B) - RSSI(B hears A)  (dB)")
    ax.set_title("Direction asymmetry (not assumed to be zero)")
    plt.setp(ax.get_xticklabels(), rotation=45, ha="right", fontsize=7)
    ax.grid(True, axis="y", alpha=0.3)
    return _save(fig, out_dir / "direction_asymmetry.png")


def condition_comparison(result: dict, out_dir: Path) -> Optional[Path]:
    segs = [s for s in result["segments"] if s.get("scenario") == "C"]
    if not segs:
        return None
    names = [s["condition"] for s in segs]
    fig, axes = plt.subplots(1, 2, figsize=(9.5, 4.2))
    for ax, key, label in ((axes[0], "rssi_dbm", "RSSI mean (dBm)"), (axes[1], "pdr_pct", "PDR (%)")):
        width = 0.38
        for i, (name, color) in enumerate(COLORS.items()):
            vals = []
            for s in segs:
                v = s["directions"][name][key]["mean"] if key == "rssi_dbm" else s["directions"][name][key]
                vals.append(v)
            xs = [j + (i - 0.5) * width for j in range(len(segs))]
            plot_x = [x for x, v in zip(xs, vals) if v is not None]
            plot_v = [v for v in vals if v is not None]
            ax.bar(plot_x, plot_v, width, color=color, label=LABELS[name])
            for x, v in zip(xs, vals):
                if v is None:
                    ax.text(x, ax.get_ylim()[0], "no\ndata", ha="center", va="bottom", fontsize=6)
        ax.set_xticks(range(len(segs)))
        ax.set_xticklabels(names, rotation=45, ha="right", fontsize=7)
        ax.set_ylabel(label)
        ax.grid(True, axis="y", alpha=0.3)
    axes[0].legend(fontsize=7)
    fig.suptitle("Condition comparison at one constant distance")
    return _save(fig, out_dir / "condition_comparison.png")


def timeseries(result: dict, out_dir: Path) -> Optional[Path]:
    ev = [e for e in result["events"] if e["direction"] == "RX" and e["rssi_dbm"] is not None and e["status"].startswith("OK")]
    if not ev or not result["segments"]:
        return None
    t0 = min(s["t_start"] for s in result["segments"])
    fig, axes = plt.subplots(2, 1, figsize=(9, 5.5), sharex=True)
    for role, name in (("A", "A_hears_B"), ("B", "B_hears_A")):
        rows = [e for e in ev if e["role"] == role and e["segment_id"]]
        xs = [(e["host_epoch"] - t0) / 60.0 for e in rows]
        axes[0].plot(xs, [e["rssi_dbm"] for e in rows], ".", ms=3, color=COLORS[name], label=LABELS[name])
        snr_rows = [e for e in rows if e["snr_db"] is not None]
        axes[1].plot([(e["host_epoch"] - t0) / 60.0 for e in snr_rows], [e["snr_db"] for e in snr_rows],
                     ".", ms=3, color=COLORS[name])
    for e in result["events"]:
        if e["kind"] == "LINK" and e["status"] == "LOST":
            for ax in axes:
                ax.axvline((e["host_epoch"] - t0) / 60.0, color="red", alpha=0.5, lw=1)
    for s in result["segments"]:
        for ax in axes:
            ax.axvspan((s["t_start"] - t0) / 60.0, (s["t_end"] - t0) / 60.0, color="#dddddd", alpha=0.3)
    axes[0].set_ylabel("RSSI (dBm)")
    axes[1].set_ylabel("SNR (dB)")
    axes[1].set_xlabel("minutes since first segment (grey = measured segment, red line = link lost)")
    axes[0].legend()
    for ax in axes:
        ax.grid(True, alpha=0.3)
    return _save(fig, out_dir / "rssi_snr_timeseries.png")


ALL_PLOTS: List[Tuple[Callable, str]] = [
    (rssi_vs_distance, "RSSI against distance"),
    (snr_vs_distance, "SNR against distance"),
    (pdr_vs_distance, "Packet delivery ratio against distance"),
    (latency_vs_distance, "Latency against distance"),
    (direction_comparison, "Both directions compared"),
    (condition_comparison, "Line of sight versus obstruction"),
    (timeseries, "RSSI and SNR over time"),
]


def make_all(result: dict, out_dir: Path) -> List[Tuple[Path, str]]:
    out_dir.mkdir(parents=True, exist_ok=True)
    made = []
    for fn, caption in ALL_PLOTS:
        p = fn(result, out_dir)
        if p is not None:
            made.append((p, caption))
    return made
