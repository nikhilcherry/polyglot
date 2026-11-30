"""Offline scoring. Workers receive only taught raw captures and requested label numbers.

Run python -m polyglot.predict.evaluate synthetic --output REPORT.json.
For real data use recordings DIRECTORY --output REPORT.json with DIRECTORY/manifest.csv.
"""
import argparse
import hashlib
import importlib.util
import itertools
import json
import multiprocessing
import os
import random
import re
import tempfile
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from . import SOLVER_VERSION, digest, frame, solve

ROOT = Path(__file__).resolve().parents[2]
COUNTS = ("right", "wrong", "abstain", "unusable", "error")


def predict_targets(training, targets):
    results = {}
    for target in targets:
        try:
            prediction = solve(training, target)
            if prediction["status"] not in ("PREDICTED", "ABSTAIN"):
                raise ValueError("unexpected solver status")
            results[target] = prediction
        except Exception as exc:
            results[target] = {"status": "ERROR", "reason": f"{type(exc).__name__}: {exc}"}
    return results


def run_worker(pool, training, targets):
    try:
        return pool.submit(predict_targets, training, targets).result()
    except Exception as exc:
        return {target: {"status": "ERROR", "reason": f"worker failed: {exc}"} for target in targets}


def write_report(path, report):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False) as out:
        json.dump(report, out, ensure_ascii=True, sort_keys=True, separators=(",", ":"))
        out.write("\n")
        temp = out.name
    os.replace(temp, path)


def noisy_pair(raw, streams, noise, bias):
    pair = []
    for rng in streams:
        timings = []
        for i, usec in enumerate(raw):
            if usec <= 0:
                continue
            center = usec + bias if i % 2 == 0 else max(60, usec - bias)
            sample = center * (1 + rng.gauss(0, noise)) + rng.gauss(0, noise * 300)
            timings.append(max(50, round(sample)))
        # The generator prints an idle trailer that a completed pulse capture omits.
        if len(timings) % 2 == 0:
            timings.pop()
        pair.append({"timings": timings, "overflow": False})
    return pair


def score_synthetic(prediction, expected, presses):
    status = prediction["status"]
    if status in ("ABSTAIN", "ERROR"):
        return {"outcome": "abstain" if status == "ABSTAIN" else "error",
                "reason": prediction["reason"]}
    if expected is None:
        return {"outcome": "error", "reason": "confident answer lacks a clean source reference",
                "predicted": prediction["parts"]}
    # Score independently of whether a noisy target is recognizable by the new profile.
    # Hiding a wrong prediction behind a rejected target would bias the benchmark.
    matches = prediction["parts"] == expected
    result = {"outcome": "right" if matches else "wrong", "target_presses": []}
    for raw in presses:
        try:
            actual = frame(raw, prediction["profile"])
            quality = "matches reference" if actual == expected else "decodes differently"
        except ValueError as exc:
            quality = str(exc)
        result["target_presses"].append(quality)
    if not matches:
        result.update(expected=expected, predicted=prediction["parts"])
    return result


def encode_bits(bits):
    timings = [4400, 2200]
    for bit in bits:
        timings.extend([550, 1650 if bit == "1" else 550])
    return {"timings": [*timings, 550], "overflow": False}


def has_number_field(labels, bit_rows):
    # Independent certificate for a bad permutation: no possible number field,
    # even allowing either bit order anywhere and every supported affine slope.
    for width in range(4, 9):
        for index in range(len(bit_rows[0]) - width + 1):
            for step in (1, -1):
                values = [int(bits[index:index + width][::step], 2) for bits in bit_rows]
                for slope in (-2, -1, 1, 2):
                    if len({value - slope * t for t, value in zip(labels, values)}) == 1:
                        return True
    return False


def control_cases(seed):
    labels = [18, 19, 21, 24, 28]

    def pair(bits):
        return [encode_bits(bits), encode_bits(bits)]

    for order in itertools.permutations(labels):
        if list(order) in (labels, labels[::-1]):
            continue
        rows = [format(t, "08b") for t in order]
        if not has_number_field(labels, rows):
            yield ("inconsistent order " + ",".join(map(str, order)),
                   {t: pair(bits) for t, bits in zip(labels, rows)}, 25)
    rng = random.Random(seed)
    for index in range(25):
        rows = ["".join(rng.choice("01") for _ in range(48)) for _ in labels]
        yield f"random {index}", {t: pair(bits) for t, bits in zip(labels, rows)}, 25
    clean = {t: pair(format(t, "08b") + "01101001") for t in labels}
    yield "missing labels", {18: clean[18], 28: clean[28]}, 25
    yield "truncated frame", {**clean, 18: [*clean[18][:1], encode_bits("1010")]}, 25
    yield "reused press sequence", {
        t: [dict(raw, ev="raw", seq=1, boot="a" * 32, experiment="b" * 32, capture_loss=False,
                 start_ms=1000, end_ms=1100) for raw in clean[t]] for t in labels}, 25
    yield "toggle within pair", {t: [encode_bits(format(t, "08b") + bit + "0110011")
                                     for bit in "01"] for t in labels}, 25
    clock = [5, 11, 60, 113, 18]
    yield "changing clock", {t: pair(format(t, "08b") + format(c, "08b"))
                             for t, c in zip(labels, clock)}, 25
    yield "unclear checksum", {t: pair(format(80, "08b") + format(t, "08b") + format(t + 1, "08b"))
                               for t in [18, 20, 26]}, 25


def compare_original(corpus, oracle, condition):
    """Replay robust.py's 3-taught, 4% case and audit the first noisy press.

    The original uses floating-point usec, a synthetic idle trailer and one
    press. The new receiver rounds to integer usec and omits the idle trailer.
    Both use the identical ordered Gaussian draws for every source duration.
    """
    taught, targets = condition["taught"], condition["targets"]
    oracle.EXTRA = True
    streams = [random.Random(1), random.Random(709)]
    oracle.random.seed(1)
    transitions, lost_reasons = Counter(), Counter()
    summary = {"usable": 0, "all_right": 0, "counts": Counter(), "signals_compared": 0,
               "stream_mismatches": 0, "encoders": {}, "transitions": transitions,
               "original_right_now_abstains": lost_reasons}
    for current in condition["encoders"]:
        name = current["encoder"]
        caps = {}
        for t, (raw, _) in corpus[name].items():
            # Replay exactly the same draws twice in the original module: once
            # to compare durations, then to score with its unmodified framer.
            state = oracle.random.getstate()
            marks, spaces = oracle.bits_of(raw, 0.04)
            original = [round(x) for pair in zip(marks, spaces) for x in pair]
            oracle.random.setstate(state)
            decoded = oracle.frame(raw, 0.04)
            if decoded:
                caps[t] = (tuple(bit for part in decoded for bit in part), tuple(map(len, decoded)))
            first, _ = noisy_pair(raw, streams, 0.04, 0)
            summary["signals_compared"] += 1
            if first["timings"] != original[:-1]:
                summary["stream_mismatches"] += 1
        if not corpus[name]:
            result = {"reason": "generator provided no timings"}
        elif not set(taught) <= caps.keys():
            result = {"reason": "missing taught frame under original decoder"}
        elif len({parts for _, parts in caps.values()}) > 1:
            result = {"reason": "original decoded shapes varied"}
        elif len({bits for bits, _ in caps.values()}) < len(caps):
            result = {"reason": "original found duplicate labels"}
        else:
            summary["usable"] += 1
            scores = oracle.evaluate({t: bits for t, (bits, _) in caps.items()}, taught)
            rows = {t: scores[t][0].lower() for t in targets if t in scores}
            summary["counts"].update(rows.values())
            summary["all_right"] += int(len(rows) == len(targets) and all(v == "right" for v in rows.values()))
            result = {"rows": rows}
            for target, old in rows.items():
                row = current["rows"][target]
                transitions[f"{old} -> {row['outcome']}"] += 1
                if old == "right" and row["outcome"] == "abstain":
                    lost_reasons[row["reason"]] += 1
        summary["encoders"][name] = result
    return summary


def synthetic(pool):
    manifest = json.loads((ROOT / "tests/synthetic_benchmark_v2.json").read_text())
    source = ROOT / manifest["source"]
    original = source.with_name("solve.py")
    generator = source.with_name("gen3.cpp")
    if (hashlib.sha256(generator.read_bytes()).hexdigest() != manifest["generator_sha256"] or
            hashlib.sha256(source.read_bytes()).hexdigest() != manifest["source_sha256"] or
            hashlib.sha256(original.read_bytes()).hexdigest() != manifest["oracle_sha256"]):
        raise ValueError("frozen corpus or scoring reference changed")
    spec = importlib.util.spec_from_file_location("original_scoring_reference", original)
    oracle = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(oracle)
    corpus = {}
    for line in source.read_text().splitlines():
        fields = line.split()
        data = corpus.setdefault(fields[0], {})
        if len(fields) > 8:
            raw = list(map(int, fields[2:]))
            bits = oracle.frame(raw, 0)
            expected = ["".join(map(str, part)) for part in bits] if bits else None
            data[int(fields[1])] = (raw, expected)
    attempts = re.findall(r'run<[^>]+>\("([^"]+)"\)', generator.read_text())
    # Preserve raw.txt order for its seeded random stream. Generators that
    # emitted no rows still get one explicit outcome per requested target.
    for name in attempts:
        corpus.setdefault(name, {})
    with_timings = sum(bool(records) for records in corpus.values())
    controls = list(control_cases(manifest["control_seed"]))
    control_inputs = [(name, sorted(training.items()), target) for name, training, target in controls]
    if digest(control_inputs) != manifest["control_inputs_sha256"]:
        raise ValueError("frozen negative control inputs changed")
    specs = [(taught, noise, bias, seed) for taught in manifest["taught_sets"]
             for noise, bias, seeds in manifest["noise_percent_bias_us_seeds"] for seed in seeds]
    report = {"source": "SIMULATED", "solver_version": SOLVER_VERSION, "manifest": manifest,
              "manifest_sha256": digest(manifest), "conditions": [], "controls": [],
              "attempted_encoders": len(corpus), "encoders_with_timings": with_timings, "failures": []}
    if (len(corpus) != manifest["attempted_encoders"] or set(attempts) != set(corpus) or
            with_timings != manifest["encoders_with_timings"] or len(specs) != 14 or len(controls) != 149):
        report["failures"].append("incomplete frozen case inventory")
    for taught, noise, bias, seed in specs:
        targets = [t for t in range(min(taught) + 1, max(taught)) if t not in taught]
        streams = [random.Random(seed), random.Random(seed + manifest["second_press_seed_offset"])]
        total = Counter(dict.fromkeys(COUNTS, 0))
        condition = {"taught": taught, "targets": targets, "noise_percent": noise, "bias_us": bias,
                     "seed": seed, "encoders": [], "all_right_encoders": 0, "counts": total}
        for name, records in corpus.items():
            pairs = {t: noisy_pair(raw, streams, noise / 100, bias) for t, (raw, _) in records.items()}
            absent = sorted(set(taught) - pairs.keys())
            predictions = {} if absent else run_worker(pool, {t: pairs[t] for t in taught}, targets)
            rows = {}
            for t in targets:
                if absent or t not in pairs:
                    row = {"outcome": "unusable", "reason": "missing training or target",
                           "missing_taught": absent, "has_target": t in pairs}
                else:
                    row = score_synthetic(predictions[t], records[t][1], pairs[t])
                rows[t] = row
            counts = Counter(row["outcome"] for row in rows.values())
            total.update(counts)
            condition["all_right_encoders"] += int(counts["right"] == len(targets))
            condition["encoders"].append({"encoder": name, "counts": counts, "rows": rows})
        if total["wrong"] or total["error"] or sum(total.values()) != manifest["attempted_encoders"] * len(targets):
            report["failures"].append({"taught": taught, "noise": noise, "bias": bias, "seed": seed})
        if noise == 4 and not bias and not total["right"]:
            report["failures"].append("no positive predictions on cleanest synthetic condition")
        report["conditions"].append(condition)
        print(f"SIMULATED taught={taught} jitter={noise}% bias={bias} seed={seed} "
              f"all-right={condition['all_right_encoders']} {dict(total)}", flush=True)
    comparison = compare_original(corpus, oracle, report["conditions"][0])
    report["original_comparison"] = comparison
    if (comparison["stream_mismatches"] or comparison["usable"] != 56 or comparison["all_right"] != 38
            or comparison["counts"] != {"right": 304, "abstain": 144}):
        report["failures"].append("starting experiment or shared noise stream diverged")
    print("SIMULATED original comparison", {key: comparison[key] for key in
          ["usable", "all_right", "counts", "signals_compared", "stream_mismatches", "transitions"]})
    for name, training, target in controls:
        prediction = run_worker(pool, training, [target])[target]
        status = prediction["status"]
        report["controls"].append({"case": name, "status": status, "reason": prediction.get("reason")})
        if status != "ABSTAIN":
            report["failures"].append(name)
    print("SIMULATED negative controls", dict(Counter(row["status"] for row in report["controls"])))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subs = parser.add_subparsers(dest="suite", required=True)
    synthetic_parser = subs.add_parser("synthetic")
    real_parser = subs.add_parser("recordings")
    real_parser.add_argument("directory", type=Path)
    for child in [synthetic_parser, real_parser]:
        child.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    with ProcessPoolExecutor(max_workers=1, mp_context=multiprocessing.get_context("spawn")) as pool:
        if args.suite == "synthetic":
            report = synthetic(pool)
        else:
            from .recordings import evaluate_recordings
            report = evaluate_recordings(args.directory, args.output, pool)
    write_report(args.output, report)
    return int(bool(report["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
