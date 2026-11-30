#!/usr/bin/env python
"""DriveLink outdoor field test: preflight, plan and run.

  python tools/outdoor_test/run_test.py preflight            find + verify both boards (NO RF)
  python tools/outdoor_test/run_test.py plan B               print a scenario's checkpoints (no hardware)
  python tools/outdoor_test/run_test.py start B              preflight -> summary -> explicit ARM -> run

`start` is the single command to use once both boards are connected. It never flashes, never
picks a port by guess, never waits forever, and never transmits before you type ARM.

Exit codes: 0 ok, 2 WAITING/BLOCKED (nothing transmitted), 3 cancelled by the operator, 4 usage.
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import boards  # noqa: E402
import plans  # noqa: E402
import session  # noqa: E402

DEFAULT_DATA_ROOT = HERE.parents[1] / "data" / "outdoor"


def cmd_preflight(args) -> int:
    deadline = time.monotonic() + max(0, args.wait)
    while True:
        pf = boards.run_preflight(ports=args.ports, all_ports=args.all_ports, probe_timeout_s=args.probe_timeout)
        if args.json:
            print(json.dumps({"state": pf.state, "missing": pf.missing, "problems": pf.problems,
                              "warnings": pf.warnings,
                              "boards": {r: {"node": f.node, "port": f.port} for r, f in pf.boards.items()}}, indent=2))
        else:
            print(boards.format_preflight(pf))
        if pf.state != "WAITING" or time.monotonic() >= deadline:
            return 0 if pf.ready else 2
        print(f"\nStill waiting ({int(deadline - time.monotonic())} s left); checking again in 3 s ...")
        time.sleep(3)


def cmd_plan(args) -> int:
    try:
        plan = plans.build_plan(args.scenario, args.distances, args.dwell, args.distance)
    except ValueError as exc:
        print(f"error: {exc}")
        return 4
    print(plans.describe(plan))
    return 0


def cmd_start(args) -> int:
    if not sys.stdin.isatty() and not args.meta:
        print("start is interactive (it needs your explicit ARM confirmation). Run it in a terminal.")
        return 4
    try:
        plan = plans.build_plan(args.scenario, args.distances, args.dwell, args.distance)
    except ValueError as exc:
        print(f"error: {exc}")
        return 4
    print(plans.describe(plan))
    if plan.safety_notice:
        print(f"\nSAFETY: {plan.safety_notice}")
        if input("Type PRIVATE to confirm this is a private, controlled area with nobody driving: ").strip() != "PRIVATE":
            print("Cancelled.")
            return 3

    # 1-6: find, identify, verify (no RF)
    deadline = time.monotonic() + max(0, args.wait)
    while True:
        pf = boards.run_preflight(ports=args.ports, all_ports=args.all_ports, probe_timeout_s=args.probe_timeout)
        print(boards.format_preflight(pf))
        if pf.state != "WAITING" or time.monotonic() >= deadline:
            break
        print(f"\nStill waiting ({int(deadline - time.monotonic())} s left) ...")
        time.sleep(3)
    if not pf.ready:
        print("\nState: READY/WAITING - not transmitting. Fix the above and run the same command again.")
        return 2

    meta = session.normalise_metadata(
        json.loads(Path(args.meta).read_text(encoding="utf-8")) if args.meta else session.collect_metadata(input, print))
    test_id = session.new_test_id(plan.scenario)
    meta.update({
        "test_id": test_id, "scenario": plan.scenario, "scenario_title": plan.title,
        "probe_interval_s": args.probe_interval,
        "firmware": {r: {k: v for k, v in f.fi.items()} for r, f in pf.boards.items()},
        "ports": {r: f.port for r, f in pf.boards.items()},
        "nodes_ids": {r: f.node for r, f in pf.boards.items()},
        "regulatory_notice": session.REGULATORY_NOTICE,
        "indoor_baseline": boards.load_baseline(),
    })

    # 8: wait for the explicit confirmation
    if not session.confirm_arm(input, print):
        print("Cancelled before any transmission.")
        return 3
    meta["arm_confirmed_utc"] = session.utc_iso(time.time())

    data_root = Path(args.data_root)
    links = {}
    try:
        for role, f in pf.boards.items():
            ser = boards.open_serial(f.port)
            link = session.BoardLink(role, f.node, f.port, ser, data_root / "raw" / test_id / f"{role}.log")
            link.start()
            links[role] = link
        time.sleep(0.5)
        for link in links.values():
            link.send("/info")
        fs = session.FieldSession(data_root, test_id, plan, links, meta, input_fn=input, print_fn=print,
                                  probe_interval_s=args.probe_interval)
        print(f"\nTest ID: {test_id}\nRaw data: {fs.raw_dir}")
        status = fs.run()
    finally:
        for link in links.values():
            link.stop()
    print(f"\nSession {status}. Raw logs: {data_root / 'raw' / test_id}")
    if not args.no_analyse:
        try:
            import analyse
            import export_report
            out = analyse.analyse_test(data_root, test_id)
            rep = export_report.export(data_root, test_id)
            print(f"Processed: {out}\nReport: {rep}")
        except Exception as exc:  # noqa: BLE001
            print(f"Analysis failed ({exc}); the raw data is safe. Re-run: python tools/outdoor_test/analyse.py {test_id}")
    return 0 if status == "completed" else 3


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--ports", nargs="+", help="examine ONLY these ports (otherwise USB serial ports are discovered)")
        p.add_argument("--all-ports", action="store_true", help="also probe USB serial ports with unknown vendor IDs")
        p.add_argument("--wait", type=int, default=0, metavar="SECONDS",
                       help="keep re-checking for missing boards for this long (default 0: check once)")
        p.add_argument("--probe-timeout", type=float, default=3.0, help="seconds to wait for each port's reply")

    p = sub.add_parser("preflight", help="detect and verify the boards; never transmits")
    common(p)
    p.add_argument("--json", action="store_true")
    p.set_defaults(fn=cmd_preflight)

    def plan_args(p):
        p.add_argument("scenario", choices=list("ABCDEabcde"))
        p.add_argument("--distances", type=float, nargs="+", help="override checkpoint distances in metres (scenario B)")
        p.add_argument("--distance", type=float, help="fixed distance in metres (scenario C needs it; A/E optional)")
        p.add_argument("--dwell", type=int, help="seconds per segment (defaults: A 300, B/C 180, D 300, E 1200)")

    p = sub.add_parser("plan", help="print the checkpoints of a scenario (no hardware)")
    plan_args(p)
    p.set_defaults(fn=cmd_plan)

    p = sub.add_parser("start", help="preflight, wait for your ARM, then run a scenario")
    plan_args(p)
    common(p)
    p.add_argument("--meta", help="JSON file with session details (site, weather, antennas); otherwise you are asked")
    p.add_argument("--probe-interval", type=float, default=30.0,
                   help="seconds between short TEXT probes (alternating A/B) that give ACK-latency samples; 0 = off")
    p.add_argument("--data-root", default=str(DEFAULT_DATA_ROOT))
    p.add_argument("--no-analyse", action="store_true")
    p.set_defaults(fn=cmd_start)
    return ap


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return args.fn(args)
    except KeyboardInterrupt:
        print("\nCancelled.")
        return 3


if __name__ == "__main__":
    sys.exit(main())
