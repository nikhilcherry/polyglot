"""Analyses a bench_p16.py capture and prints the P1.6 reliability report (markdown).

Message level (per load level):
  sent / delivered-to-app / PDR, duplicates delivered (must be 0), sender outcomes
  (DELIVERED after k tries, DROPPED + reason), end-to-end latency = PC write -> the other
  board prints the CHAT line (includes USB serial both ways, ~2-5 ms).
Frame level (every TX line on one board is matched with an RX line on the other board for
the same type + seq within +-0.4 s of PC time):
  frames sent, frames lost, of which "collision" = the receiver itself had a frame on air
  overlapping this one (half-duplex: both lost), and "other" (CAD/turnaround deafness,
  CRC errors, missed preamble).
Counters per level come from the /stats lines the harness requests after each level.

Usage: python analyse_p16.py capture.json [--json summary.json]
"""
import json
import re
import statistics
import sys
from collections import defaultdict

TX_RE = re.compile(r"\] TX (\w+) seq (\d+) try (\d+) busy (\d+) pwr (-?\d+) dBm age (\d+) ms \| on-air ([\d.]+) ms(?: \"(.*)\")?")
RX_RE = re.compile(r"-> (ACCEPTED|REJECTED \((\w+)\)) (\w+) from ([0-9A-F]{8}) seq (\d+)")
CHAT_RX_RE = re.compile(r"CHAT (\w) <- (\w) \"(.*)\"")
DELIV_RE = re.compile(r"DELIVERED TEXT seq (\d+) tries (\d+) age (\d+) ms ack-rtt (\d+) ms \"(.*)\"")
DROP_RE = re.compile(r"DROPPED (\w+) seq (\d+) reason (\w+) tries (\d+) busy (\d+) age (\d+) ms \"(.*)\"")
STATS_RE = re.compile(r"STATS node (\w) (.*)")


def pct(values, p):
    if not values:
        return None
    v = sorted(values)
    k = max(0, min(len(v) - 1, int(round(p / 100.0 * len(v) + 0.5)) - 1))  # nearest rank
    return v[k]


def parse_stats(rest):
    out = {}
    toks = rest.split()
    for i in range(0, len(toks) - 1, 2):
        k, val = toks[i], toks[i + 1]
        try:
            out[k] = float(val) if "/" not in val else [float(x) for x in val.split("/")]
        except ValueError:
            out[k] = val
    return out


def main():
    cap = json.load(open(sys.argv[1]))
    writes, marks, lines = cap["writes"], cap["marks"], cap["lines"]
    other = {"A": "B", "B": "A"}

    # ---- parse per board ----
    tx = {r: [] for r in "AB"}       # dict(t, type, seq, try, busy, air, text)
    rx = {r: [] for r in "AB"}       # dict(t, verdict, type, sender, seq)
    chat_rx = {r: [] for r in "AB"}  # (t, src, text)
    deliv = {r: {} for r in "AB"}    # text -> (tries, age, ackrtt)
    drops = {r: [] for r in "AB"}    # (t, type, reason, tries, text)
    stats = {r: [] for r in "AB"}    # (t, dict)
    for r in "AB":
        for t, l in lines[r]:
            if m := TX_RE.search(l):
                tx[r].append(dict(t=t, type=m[1], seq=int(m[2]), tries=int(m[3]), busy=int(m[4]),
                                  air=float(m[7]), text=m[8], matched=False))
            elif m := RX_RE.search(l):
                rx[r].append(dict(t=t, verdict=m[2] or "ACCEPTED", type=m[3], sender=m[4], seq=int(m[5]),
                                  used=False))
            elif m := CHAT_RX_RE.search(l):
                chat_rx[r].append((t, m[2], m[3]))
            elif m := DELIV_RE.search(l):
                deliv[r][m[5]] = (int(m[2]), int(m[3]), int(m[4]))
            elif m := DROP_RE.search(l):
                drops[r].append((t, m[1], m[3], int(m[4]), m[7]))
            elif m := STATS_RE.search(l):
                stats[r].append((t, parse_stats(m[2])))

    # ---- frame matching (TX on X -> RX on Y) ----
    for x in "AB":
        y = other[x]
        for f in tx[x]:
            for g in rx[y]:
                if g["used"] or g["type"] != f["type"] or g["seq"] != f["seq"]:
                    continue
                if abs(g["t"] - f["t"]) <= 0.4:
                    g["used"] = True
                    f["matched"] = True
                    f["rx_verdict"] = g["verdict"]
                    break
    # Collision = the receiver's own transmission overlapped this frame (PC clock, +-3 ms slack).
    for x in "AB":
        y = other[x]
        for f in tx[x]:
            if f["matched"]:
                continue
            a0, a1 = f["t"] - f["air"] / 1000.0, f["t"]
            f["collided"] = any(g["t"] - g["air"] / 1000.0 < a1 + 0.003 and g["t"] > a0 - 0.003 for g in tx[y])

    def in_window(t, mk):
        return mk["start"] - 0.5 <= t <= mk["end"]

    # ---- per level report ----
    summary = []
    prev_stats = {r: None for r in "AB"}
    # Stats taken right before the first level = the /stats requested at start-up.
    for r in "AB":
        first = [s for t, s in stats[r] if t < marks[0]["start"]]
        prev_stats[r] = first[-1] if first else None

    print("| Level | Msgs sent | Delivered (unique) | PDR | Dup delivered | Failed | Retries | Dup suppressed | "
          "Latency median / p95 / max (ms) | Frames sent | Lost | of which collision | CAD runs / detected / rx-busy |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    all_lat = []
    for mk in marks:
        lvl = mk["level"]
        ws = [w for w in writes if w["level"] == lvl]
        lat, delivered, dupdel, failed = [], 0, 0, 0
        for w in ws:
            y = other[w["src"]]
            hits = [t for t, src, text in chat_rx[y] if src == w["src"] and text == w["text"]]
            if hits:
                delivered += 1
                lat.append((hits[0] - w["t"]) * 1000.0)
                dupdel += len(hits) - 1
            if any(d[4] == w["text"] for d in drops[w["src"]]):
                failed += 1
        all_lat += lat
        frames = [f for r in "AB" for f in tx[r] if in_window(f["t"], mk)]
        lost = [f for f in frames if not f["matched"]]
        coll = [f for f in lost if f.get("collided")]
        retries = sum(1 for f in frames if f["type"] == "TEXT" and f["tries"] > 1)
        # counter deltas from the /stats taken after this level
        d = {}
        for r in "AB":
            after = [s for t, s in stats[r] if mk["start"] <= t <= mk["end"] + 0.5]
            if after and prev_stats[r]:
                a, b = after[-1], prev_stats[r]
                d[r] = {k: a[k] - b[k] for k in a if isinstance(a[k], float) and isinstance(b.get(k), float)}
                prev_stats[r] = after[-1]
        g = lambda k: int(sum(d[r].get(k, 0) for r in d))
        row = dict(level=lvl, sent=len(ws), delivered=delivered, dup_delivered=dupdel, failed=failed,
                   retries=retries, dup_suppressed=g("dupSuppressed"),
                   lat_median=statistics.median(lat) if lat else None, lat_p95=pct(lat, 95),
                   lat_max=max(lat) if lat else None, frames=len(frames), lost=len(lost), collisions=len(coll),
                   lost_types=dict(sorted({t: sum(1 for f in lost if f["type"] == t) for t in
                                           {f["type"] for f in lost}}.items())),
                   cad_runs=g("cadRuns"), cad_detected=g("cadDetected"), rx_busy=g("rxBusy"),
                   cad_rx_frames=g("cadRxFrames"), cad_rx_timeouts=g("cadRxTimeouts"),
                   air_ms={r: d[r].get("txAirMs", 0) for r in d}, charged_ms={r: d[r].get("chargedMs", 0) for r in d},
                   duration_s=mk["end"] - mk["start"], pong_timeouts=g("pongTimeouts"),
                   duty_deferrals=g("dutyDeferrals"))
        summary.append(row)
        f1 = lambda v: "-" if v is None else f"{v:.0f}"
        print(f"| {lvl} | {row['sent']} | {delivered} | {100.0 * delivered / max(1, len(ws)):.1f}% | {dupdel} | "
              f"{failed} | {retries} | {row['dup_suppressed']} | {f1(row['lat_median'])} / {f1(row['lat_p95'])} / "
              f"{f1(row['lat_max'])} | {len(frames)} | {len(lost)} {row['lost_types'] or ''} | {len(coll)} | "
              f"{row['cad_runs']} / {row['cad_detected']} / {row['rx_busy']} |")

    tot_sent = sum(r["sent"] for r in summary)
    tot_del = sum(r["delivered"] for r in summary)
    tot_frames = sum(r["frames"] for r in summary)
    print()
    print(f"Total: {tot_del}/{tot_sent} delivered ({100.0 * tot_del / max(1, tot_sent):.1f}%), "
          f"duplicates delivered {sum(r['dup_delivered'] for r in summary)}, "
          f"retries {sum(r['retries'] for r in summary)}, dup suppressed {sum(r['dup_suppressed'] for r in summary)}, "
          f"frames {tot_frames}, lost {sum(r['lost'] for r in summary)}, "
          f"collisions {sum(r['collisions'] for r in summary)}")
    if all_lat:
        print(f"Latency all levels: median {statistics.median(all_lat):.0f} ms, p95 {pct(all_lat, 95):.0f} ms, "
              f"max {max(all_lat):.0f} ms (n={len(all_lat)})")

    print()
    print("| Level | Duration s | Air A ms | Air B ms | Duty A | Duty B | CAD->RX frames / timeouts | PONG timeouts | Duty deferrals |")
    print("|---|---|---|---|---|---|---|---|---|")
    for r in summary:
        da = r["air_ms"].get("A", 0)
        db = r["air_ms"].get("B", 0)
        dur = r["duration_s"]
        print(f"| {r['level']} | {dur:.0f} | {da:.0f} | {db:.0f} | {100 * da / 1000 / dur:.2f}% | "
              f"{100 * db / 1000 / dur:.2f}% | {r['cad_rx_frames']} / {r['cad_rx_timeouts']} | {r['pong_timeouts']} | "
              f"{r['duty_deferrals']} |")

    # Sender-side view: tries distribution and on-device ACK RTT.
    tries = defaultdict(int)
    ackrtt = []
    for r in "AB":
        for text, (k, age, rtt) in deliv[r].items():
            tries[k] += 1
            ackrtt.append(rtt)
    print()
    print("Delivered after k tries:", dict(sorted(tries.items())))
    if ackrtt:
        print(f"On-device ACK RTT (first TX -> ACK): median {statistics.median(ackrtt):.0f} ms, "
              f"p95 {pct(ackrtt, 95):.0f} ms, max {max(ackrtt)} ms")
    for r in "AB":
        for d in drops[r]:
            if d[1] == "TEXT":
                print(f"DROPPED on {r}: {d}")
    for r in "AB":
        if stats[r]:
            s = stats[r][-1][1]
            print(f"Final {r}: dutyPpm {s.get('dutyPpm')} chargedMs {s.get('chargedMs')} txAirMs {s.get('txAirMs')} "
                  f"cadAvgUs {s.get('cadAvgUs')} cadMaxUs {s.get('cadMaxUs')} txStartUs {s.get('txStartUs')} "
                  f"loopMaxUs {s.get('loopMaxUs')} oledPageMaxUs {s.get('oledPageMaxUs')} crc {s.get('crc')} "
                  f"hdr {s.get('hdr')} armedExpired {s.get('armedExpired')}")

    if "--json" in sys.argv:
        json.dump(summary, open(sys.argv[sys.argv.index("--json") + 1], "w"), indent=1)


if __name__ == "__main__":
    main()
