"""Import one unedited Shreyas 02_ir_rx_dump log per press, with explicit CSV labels.

A session is a single remote and a single collection of settings. A SHA-256
freeze beside the CSV binds the input bytes, split and solver implementation
before the first prediction. A changed session requires a new collection.
"""
import csv
import hashlib
import io
import os
import re
from collections import Counter, defaultdict
from pathlib import Path

from . import SOLVER_VERSION, canonical_json, digest, frame, make_profile
from .evaluate import run_worker

COLUMNS = "session remote model type button temperature press mode fan power settings file".split()
TAUGHT = {"ac": (18, 21, 28), "sony": (1, 2, 4, 9)}
LABELS = {"ac": range(18, 29), "sony": range(1, 10)}
NEGATIVES = {"mode", "fan", "power_off"}
RAW = re.compile(r"\buint16_t\s+rawData\s*\[\s*(\d+)\s*\]\s*=\s*\{([^{}]*)\}\s*;", re.S)
LIMIT = 128 * 1024


def parse_dump(data):
    """Read only the raw array. Decoded values, names and sketch comments are never evidence."""
    text = data.decode("utf-8-sig")
    if re.search(r"\b(?:overflow(?:ed)?|truncat(?:ed|ion)|incomplete)\b", text, re.I):
        raise ValueError("dump reports overflow, truncation or incomplete data")
    matches = list(RAW.finditer(text))
    if (len(matches) != 1 or len(re.findall(r"\brawData\b", text)) != 1 or
            text.count("---- frame ----") > 1 or
            (matches and "---- frame ----" in text[matches[0].end():])):
        raise ValueError("expected one complete raw array and an unambiguous press boundary")
    count, body = matches[0].groups()
    if not re.fullmatch(r"\s*\d+(?:\s*,\s*\d+)*\s*,?\s*", body):
        raise ValueError("invalid raw array element")
    values = [int(item) for item in re.findall(r"\d+", body)]
    if len(values) != int(count) or not all(0 <= v <= 65535 for v in values):
        raise ValueError("raw array length or uint16_t element is invalid")
    # resultToSourceCode splits long durations into 65535,0,remainder chunks.
    timings = []
    continuation = False
    for index, value in enumerate(values):
        if not value:
            if continuation or index == 0 or values[index - 1] != 65535 or index == len(values) - 1:
                raise ValueError("ambiguous zero in raw array")
            continuation = True
        elif continuation:
            timings[-1] += value
            continuation = False
        else:
            timings.append(value)
    # The sketch has a 1024-slot buffer including its leading idle. A full
    # buffer cannot prove a complete signal (the sketch omits results.overflow).
    if not 3 <= len(timings) < 1023 or len(timings) % 2 == 0:
        raise ValueError("short, saturated or incomplete mark/space capture")
    return {"timings": timings, "overflow": False}


def sony_press(raw):
    """Offline Sony SIRC only. Split on a long space, verify every repeated part.

    SIRC carries bits in marks. Translate one fully validated logical command
    to pulse-distance symbols for the offline solver, never for node matching.
    """
    chunks = [[]]
    for index, duration in enumerate(raw["timings"]):
        if index % 2 and 5000 <= duration < 50000:
            chunks.append([])
        else:
            chunks[-1].append(duration)
    parts = []
    for chunk in chunks:
        if (len(chunk) not in (25, 31, 41) or not 1800 <= chunk[0] <= 3000 or
                any(not 450 <= space <= 750 for space in chunk[1::2])):
            raise ValueError("unsupported Sony header, spaces or repeat boundary")
        bits = []
        for mark in chunk[2::2]:
            if 450 <= mark <= 750:
                bits.append("0")
            elif 900 <= mark <= 1500:
                bits.append("1")
            else:
                raise ValueError("ambiguous Sony bit mark")
        parts.append("".join(bits))
    if len(set(parts)) != 1:
        raise ValueError("Sony repeats disagree within this press")
    from .evaluate import encode_bits
    return encode_bits(parts[0]), len(parts)


def labeled(row):
    kind = row["type"]
    uncertain = {"?", "unknown", "unclear", "unsure", "uncertain", "unverified"}
    if any(row[k].casefold() in uncertain for k in COLUMNS if k != "file"):
        raise ValueError("manifest contains an uncertain label, identity or setting")
    if not all(row[k] for k in ("session", "remote", "model", "button", "press", "file")):
        raise ValueError("missing session, remote, model, button, press or file")
    if kind not in TAUGHT:
        raise ValueError("type must be ac or sony")
    if row["press"] not in ("1", "2"):
        raise ValueError("press must be 1 or 2")
    if kind == "ac":
        if any(not row[k] for k in ("mode", "fan", "power", "settings")):
            raise ValueError("missing AC settings")
        if row["button"] in NEGATIVES:
            if row["temperature"] and not re.fullmatch(r"\d+", row["temperature"]):
                raise ValueError("unclear negative-control temperature")
            return "control", row["button"]
        if row["button"] not in ("temperature", "temp"):
            raise ValueError("unknown AC operation (use temperature, mode, fan or power_off)")
        value = row["temperature"]
    else:
        if row["temperature"]:
            raise ValueError("Sony digit cannot have a temperature label")
        value = row["button"]
    if not re.fullmatch(r"\d+", value) or int(value) not in LABELS[kind]:
        raise ValueError("missing, unclear or out-of-range label")
    value = int(value)
    return ("train" if value in TAUGHT[kind] else "score"), value


def load_folder(directory):
    manifest_path = directory / "manifest.csv"
    if manifest_path.is_symlink() or not manifest_path.is_file():
        raise ValueError("manifest.csv is required")
    csv_bytes = manifest_path.read_bytes()
    reader = csv.DictReader(io.StringIO(csv_bytes.decode("utf-8-sig"), newline=""), strict=True)
    if list(reader.fieldnames or []) != COLUMNS:
        raise ValueError("manifest.csv header differs from the recording guide")
    rows, captures, names, identities = [], {}, set(), defaultdict(list)
    for line, fields in enumerate(reader, 2):
        row = {k: (fields.get(k) or "").strip() for k in COLUMNS}
        row.update(line=line, errors=[], split="unknown", label=None, sha256=None)
        rows.append(row)
        if None in fields or None in fields.values():
            row["errors"].append("unexpected number of CSV fields")
        try:
            row["split"], row["label"] = labeled(row)
        except ValueError as exc:
            row["errors"].append(str(exc))
        try:
            rel = Path(row["file"])
            if (rel.is_absolute() or ".." in rel.parts or rel.suffix.lower() not in (".log", ".txt")
                    or (directory / rel).resolve() != directory / rel):
                raise ValueError("expected a relative .txt or .log path inside the recording folder")
            names.add(rel.as_posix())
            path = directory / rel
            stat = path.stat()
            if not path.is_file() or stat.st_size > LIMIT:
                raise ValueError("expected a regular dump file under 128 KiB")
            identities[(stat.st_dev, stat.st_ino)].append(row)
            data = path.read_bytes()
            row["sha256"] = hashlib.sha256(data).hexdigest()
            capture = parse_dump(data)
            if row["type"] == "sony":
                capture, row["repeat_count"] = sony_press(capture)
            captures[line] = capture
        except (ValueError, OSError) as exc:
            row["errors"].append(str(exc))
    for grouped in identities.values():
        if len(grouped) > 1:
            for row in grouped:
                row["errors"].append("same source file reused for multiple manifest rows")
    ignored = sorted(p.relative_to(directory).as_posix() for p in directory.rglob("*")
                     if p.is_file() and p.name not in ("manifest.csv", "manifest.freeze.json")
                     and p.relative_to(directory).as_posix() not in names)
    solver_dir = Path(__file__).resolve().parent
    solver_files = {name: hashlib.sha256((solver_dir / name).read_bytes()).hexdigest()
                    for name in ["solver.py", "profile.py", "matcher.py", "digest.py"]}
    return ({"version": 1, "solver_version": SOLVER_VERSION, "solver_source": solver_files,
             "csv_sha256": hashlib.sha256(csv_bytes).hexdigest(), "rows": rows,
             "unlisted_files": ignored}, captures)


def freeze(directory, manifest):
    path = directory / "manifest.freeze.json"
    evidence = {"sha256": digest(manifest), "manifest": manifest}
    encoded = canonical_json(evidence) + "\n"
    try:
        with path.open("x", encoding="utf-8") as out:
            out.write(encoded)
            out.flush()
            os.fsync(out.fileno())
    except FileExistsError:
        if path.is_symlink() or path.read_text() != encoded:
            raise ValueError("frozen session changed; collect a new session before evaluating again")
    return evidence["sha256"]


def session_result(rows, captures, pool):
    kinds = {r["type"] for r in rows}
    remotes = {(r["remote"], r["model"]) for r in rows}
    problems = []
    result = {"session": rows[0]["session"], "remote": rows[0]["remote"], "type": rows[0]["type"],
              "files": [r["line"] for r in rows], "issues": problems,
              "labels": [], "controls": [], "pass": False}
    if len(kinds) != 1 or len(remotes) != 1 or rows[0]["type"] not in TAUGHT:
        problems.append("session must have exactly one remote, model and supported type")
        return result
    kind = rows[0]["type"]
    sets = {tuple(r[k] for k in ("mode", "fan", "power", "settings"))
            for r in rows if r["split"] in ("train", "score")}
    if len(sets) != 1:
        problems.append("settings changed or missing within temperature/digit series")
    if any(r["errors"] for r in rows):
        problems.append("one or more manifest rows are unusable")
    pairs, taught = {}, TAUGHT[kind]
    for label in LABELS[kind]:
        matches = [r for r in rows if r["label"] == label]
        good = sorted((r for r in matches if not r["errors"]), key=lambda r: r["press"])
        if len(matches) == 2 and [r["press"] for r in good] == ["1", "2"]:
            pairs[label] = [captures[r["line"]] for r in good]
        else:
            problems.append(f"{label} needs exactly two separately labeled usable presses")
    training = {t: pairs[t] for t in taught if t in pairs}
    predictions, profile = {}, None
    if len(training) == len(taught) and len(sets) == 1:
        try:
            profile = make_profile([event for pair in training.values() for event in pair])
            predictions = run_worker(pool, training, [t for t in LABELS[kind] if t not in taught])
        except ValueError as exc:
            problems.append(f"unusable training: {exc}")
    accepted = {}
    for label in LABELS[kind]:
        actual, errors = [], []
        for raw in pairs.get(label, []):
            try:
                if profile is None:
                    raise ValueError("no usable training profile")
                actual.append(frame(raw, profile))
            except ValueError as exc:
                errors.append(str(exc))
        row = {"label": label, "split": "train" if label in taught else "score",
               "actual": actual, "errors": errors, "pair_matches": len(actual) == 2 and actual[0] == actual[1]}
        prediction = predictions.get(label, {})
        status = prediction.get("status")
        if status == "PREDICTED":
            row["predicted"] = prediction["parts"]
        if status == "PREDICTED" and any(bits != row["predicted"] for bits in actual):
            outcome = "wrong"
        elif status in ("ABSTAIN", "ERROR"):
            outcome = "abstain" if status == "ABSTAIN" else "error"
            row["reason"] = prediction["reason"]
        elif not row["pair_matches"]:
            outcome = "unusable"
        elif label in taught:
            outcome = "taught"
        elif status == "PREDICTED":
            outcome = "right"
        else:
            outcome = "unusable"
        row["outcome"] = outcome
        if outcome in ("taught", "right"):
            accepted[label] = actual[0]
        result["labels"].append(row)
    if len({tuple(v) for v in accepted.values()}) != len(accepted):
        problems.append("different labels produce identical complete frames")
    result["counts"] = dict(Counter(r["outcome"] for r in result["labels"]))
    if kind == "ac":
        covered = [accepted[t] for t in range(18, 24) if t in accepted]
        for op in sorted(NEGATIVES):
            matches = [r for r in rows if r["split"] == "control" and r["label"] == op]
            if not matches:
                result["controls"].append({"button": op, "outcome": "missing"})
            for r in matches:
                check = {"button": op, "line": r["line"], "outcome": "unverified"}
                if not r["errors"] and len(covered) == 6 and profile:
                    try:
                        actual = frame(captures[r["line"]], profile)
                        check["outcome"] = "unsafe trigger" if actual in covered else "ignored"
                    except ValueError as exc:
                        check["reason"] = str(exc)
                        # A clean alternate shape can also be ruled out. A
                        # clipped or otherwise ambiguous press proves nothing.
                        raw = captures[r["line"]]
                        try:
                            separate = make_profile([raw])
                            parts = frame(raw, separate)
                            shape = [len(part) for part in parts]
                            if shape != [part["bits"] for part in profile["parts"]]:
                                check["outcome"] = "different shape (unverified)"
                        except ValueError:
                            pass
                result["controls"].append(check)
    result["pass"] = len(accepted) == len(LABELS[kind]) and not problems
    result["range_controls_pass"] = kind == "ac" and all(
        c["outcome"] == "ignored" for c in result["controls"])
    return result


def evaluate_recordings(directory, output, pool):
    directory, output = Path(directory).resolve(), Path(output).resolve()
    if output.is_relative_to(directory) or output.suffix.lower() != ".json":
        raise ValueError("write the JSON report outside the source recording directory")
    report = {"status": "NOT DONE", "demo_choice": "UNDECIDED", "sessions": [], "failures": []}
    if not directory.is_dir() or not any(directory.iterdir()):
        report["failures"].append("no recording files")
        return report
    try:
        manifest, captures = load_folder(directory)
        report["manifest"] = manifest
        report["manifest_sha256"] = freeze(directory, manifest)
    except (ValueError, OSError, csv.Error) as exc:
        report["failures"].append(str(exc))
        report["files"] = sorted(p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file())
        return report
    if manifest["unlisted_files"]:
        report["failures"].append("unlisted files were skipped")
    groups = defaultdict(list)
    for row in manifest["rows"]:
        groups[row["session"]].append(row)
    for rows in groups.values():
        session = session_result(rows, captures, pool)
        report["sessions"].append(session)
        if session["type"] == "ac" and not session.get("range_controls_pass"):
            report["failures"].append({"session": session["session"], "error": "range controls failed or unverified"})
        if not session["pass"]:
            report["failures"].append({"session": session["session"], "error": "collection did not pass"})
    if not groups:
        report["failures"].append("manifest has no rows")
        return report
    ac = [s for s in report["sessions"] if s["type"] == "ac"]
    if not captures:
        report["failures"].append("no usable recording files")
        return report
    report["status"] = "REAL RECORDING"
    approved = {s["remote"] for s in ac if s["pass"] and s["range_controls_pass"]}
    wrong = sum(s.get("counts", {}).get("wrong", 0) for s in ac)
    unsafe = any(c["outcome"] == "unsafe trigger" for s in ac for c in s["controls"])
    if unsafe:
        report["failures"].append("negative control matched the active temperature range")
    report.update(passing_ac_remotes=sorted({s["remote"] for s in ac if s["pass"]}),
                  ac_with_verified_controls=sorted(approved), ac_wrong=wrong)
    if any(row["type"] == "ac" and row["line"] in captures for row in manifest["rows"]):
        report["demo_choice"] = "PREDICTION" if len(approved) >= 2 and not wrong and not unsafe else "CALL BUTTON"
    if len({s["remote"] for s in ac if s["pass"]}) == 1:
        report["note"] = "Only one AC remote passed. There is no backup remote."
    return report
