"""Score the original sealed synthetic presses against the frozen solver."""
import argparse
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
import hashlib
import json
import multiprocessing
from pathlib import Path
import runpy

from polyglot.predict.evaluate import run_worker, write_report

ROOT = Path(__file__).resolve().parents[1]
DIGEST = "29e9d023cfc75a1cd08e01a8f5fe9f2181133288a69c3f9bd78c1b07567dafcb"
TAUGHT = (18, 21, 28)
TARGETS = tuple(t for t in range(19, 28) if t not in TAUGHT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    raw = (ROOT / "tests/holdout/signals.json").read_bytes()
    if hashlib.sha256(raw).hexdigest() != DIGEST:
        raise SystemExit("Sealed synthetic input digest changed")
    groups = defaultdict(dict)
    for row in json.loads(raw):
        records = groups[row["remote"]]
        t = row["temperature"]
        if t in records or len(row["presses"]) != 2:
            raise SystemExit("Incomplete or ambiguous sealed pair")
        records[t] = row["presses"]
    if len(groups) != 12 or any(set(records) != set(range(18, 29)) for records in groups.values()):
        raise SystemExit("Sealed inventory differs from the recorded 12 groups and 11 labels")

    # This earlier, independent decoder is also the public benchmark's scoring reference.
    reference = runpy.run_path(str(ROOT / "tests/baseline/predict-experiment/solve.py"))["frame"]
    rows = []
    with ProcessPoolExecutor(max_workers=1, mp_context=multiprocessing.get_context("spawn")) as pool:
        for group, records in sorted(groups.items()):
            training = {t: [{"timings": press, "overflow": False} for press in records[t]] for t in TAUGHT}
            predictions = run_worker(pool, training, TARGETS)
            counts = Counter()
            for target in TARGETS:
                prediction = predictions[target]
                actual = []
                for press in records[target]:
                    parts = reference(press, 0)
                    actual.append(["".join(map(str, part)) for part in parts] if parts else None)
                if prediction["status"] == "ABSTAIN":
                    outcome = "abstain"
                elif prediction["status"] != "PREDICTED":
                    outcome = "error"
                elif not all(actual) or actual[0] != actual[1]:
                    outcome = "unscorable"
                else:
                    outcome = "right" if prediction["parts"] == actual[0] else "wrong"
                counts[outcome] += 1
                rows.append({"group": group, "target": target, "outcome": outcome,
                             "predicted": prediction.get("parts"), "reference_presses": actual,
                             "reason": prediction.get("reason")})
            print(f"SIMULATED sealed group {group}: {dict(counts)}")
    totals = Counter(r["outcome"] for r in rows)
    write_report(args.output, {"source": "SIMULATED", "sha256": DIGEST, "taught": TAUGHT,
                               "targets": TARGETS, "outcomes": rows, "counts": totals})
    print(f"SIMULATED sealed total: {dict(totals)}")
    return int(any(totals[k] for k in ("wrong", "error", "unscorable")))


if __name__ == "__main__":
    raise SystemExit(main())
