"""Generated dump fixtures only. These tests make no real-remote claims."""

import csv
import hashlib
import json
from concurrent.futures import Future

import pytest

from polyglot.predict import digest
from polyglot.predict import evaluate as E
from polyglot.predict import recordings as R


class InspectPool:
    def __init__(self, answer=None):
        self.calls = []
        self.answer = answer

    def submit(self, fn, training, targets):
        self.calls.append((training, targets))
        job = Future()
        job.set_result(self.answer(training, targets) if self.answer else fn(training, targets))
        return job


def raw_ac(label, mode=0):
    byte = 2 * label + 1
    bits = "".join(format(b, "08b") for b in (0xB2 ^ mode, 0x4D, byte, 255 - byte))
    return E.encode_bits(bits)["timings"]


def dump(timings, protocol="UNKNOWN"):
    return (f"---- frame ----\nProtocol  : {protocol}\nCode      : 0xABCD\n"
            f"uint16_t rawData[{len(timings)}] = {{{', '.join(map(str, timings))}}};  // {protocol}\n"
            "uint8_t state[2] = {0xFF, 0x00};\n").encode()


def sony(bits, repeat=None):
    def part(command):
        values = [2400, 600]
        for bit in command:
            values.extend((1200 if bit == "1" else 600, 600))
        return values[:-1]
    return part(bits) + [12000] + part(repeat or bits)


def write_manifest(path, rows):
    with (path / "manifest.csv").open("w", newline="") as out:
        writer = csv.DictWriter(out, fieldnames=R.COLUMNS)
        writer.writeheader()
        writer.writerows(rows)


def collection(path, remote="one", alter=None):
    rows = []
    for label in [*range(18, 29), "mode", "fan", "power_off"]:
        for press in (1, 2) if isinstance(label, int) else (1,):
            name = f"{remote}-{label}-{press}.txt"
            row = dict(session=remote + "-v1", remote=remote, model="test model", type="ac",
                       button="temperature" if isinstance(label, int) else label,
                       temperature=str(label) if isinstance(label, int) else "22", press=press,
                       mode="cool", fan="auto", power="on", settings="swing off", file=name)
            true = alter(label, press) if alter else label
            signal = raw_ac(true) if isinstance(true, int) else raw_ac(22, mode=1)
            (path / name).write_bytes(dump(signal))
            rows.append(row)
    return rows


@pytest.mark.parametrize("name", ["UNKNOWN", "DAIKIN", "SONY"])
def test_extracts_only_raw_timings_from_known_and_unknown(name):
    timings = [65535, 0, 7000, 600, 1200]
    assert R.parse_dump(dump(timings, name)) == {"timings": [72535, 600, 1200], "overflow": False}


@pytest.mark.parametrize("source", [
    b"uint16_t rawData[3]={1,2", b"uint16_t rawData[5]={1,2,3};", dump([1, 2, 0]),
    dump([1, 2, 3]) * 2, dump([1, 2, 3]) + b"---- frame ----", b"Code : 0x1234",
    dump([1] * 1023), dump([1, 2, 3, 4]), dump([2, 3, 2]) + b"buffer overflow",
    dump([2, 3, 2]) + b"uint16_t rawData[11] = {", b"uint16_t rawData[3]={5, nan, 5};",
])
def test_incomplete_ambiguous_and_saturated_dumps_are_unusable(source):
    with pytest.raises(ValueError):
        R.parse_dump(source)


def test_sony_sirc_repeats_must_have_clear_boundaries_and_identical_complete_commands():
    bits = "001010101101"
    result, repeats = R.sony_press(R.parse_dump(dump(sony(bits), "SONY")))
    assert repeats == 2 and result == E.encode_bits(bits)
    for unsafe in [sony(bits, bits[::-1]), sony(bits)[:-2], [600] + sony(bits)[1:],
                   sony(bits)[:25] + [800] + sony(bits)[26:]]:
        with pytest.raises(ValueError):
            R.sony_press({"timings": unsafe, "overflow": False})


def test_frozen_manifest_two_remotes_and_training_isolation(tmp_path):
    path = tmp_path / "inputs"
    path.mkdir()
    rows = collection(path, "a") + collection(path, "b")
    write_manifest(path, rows)
    originals = {p.name: p.read_bytes() for p in path.iterdir()}

    def inspect(training, targets):
        assert (path / "manifest.freeze.json").is_file()
        assert set(training) == {18, 21, 28} and len(targets) == 8
        for label, presses in training.items():
            assert len(presses) == 2
            assert all(p == {"overflow": False, "timings": raw_ac(label)} for p in presses)
        return E.predict_targets(training, targets)

    pool = InspectPool(inspect)
    report = R.evaluate_recordings(path, tmp_path / "scores.json", pool)
    assert report["failures"] == [] and report["demo_choice"] == "PREDICTION"
    assert len(pool.calls) == 2 and report["passing_ac_remotes"] == ["a", "b"]
    for session in report["sessions"]:
        assert session["counts"] == {"taught": 3, "right": 8}
        assert all(row["pair_matches"] for row in session["labels"])
    assert len(report["manifest"]["rows"]) == 50
    assert all((path / name).read_bytes() == content for name, content in originals.items())
    frozen = json.loads((path / "manifest.freeze.json").read_text())
    assert report["manifest_sha256"] == frozen["sha256"] == digest(frozen["manifest"])
    row = report["manifest"]["rows"][0]
    assert row["sha256"] == hashlib.sha256(originals[row["file"]]).hexdigest()
    assert R.evaluate_recordings(path, tmp_path / "again.json", pool) == report
    (path / rows[-1]["file"]).write_bytes(dump(raw_ac(22)))
    changed = R.evaluate_recordings(path, tmp_path / "fresh-output.json", pool)
    assert len(pool.calls) == 4 and "frozen session changed" in changed["failures"][0]


def test_scores_disagreements_even_if_only_one_reserved_press_is_wrong(tmp_path):
    path = tmp_path / "inputs"
    path.mkdir()
    rows = collection(path, alter=lambda label, press: 19 if label == 20 and press == 2 else label)
    write_manifest(path, rows)
    report = R.evaluate_recordings(path, tmp_path / "report.json", InspectPool())
    session = report["sessions"][0]
    assert report["failures"] and report["ac_wrong"] == 1 and report["demo_choice"] == "CALL BUTTON"
    assert session["counts"] == {"taught": 3, "right": 7, "wrong": 1}
    row = next(r for r in session["labels"] if r["label"] == 20)
    assert not row["pair_matches"] and row["predicted"] == row["actual"][0] != row["actual"][1]


def test_reports_every_missing_unclear_or_reused_file_and_never_guesses(tmp_path):
    path = tmp_path / "inputs"
    path.mkdir()
    rows = collection(path)
    rows[0]["temperature"] = ""
    rows[1]["file"] = "../outside.txt"
    rows[2]["file"] = rows[3]["file"]
    rows[4]["file"] = "nonexistent.txt"
    (path / "orphan.txt").write_bytes(b"not a recording")
    (path / rows[5]["file"]).write_text("Protocol: 0x1234")
    write_manifest(path, rows)
    pool = InspectPool()
    report = R.evaluate_recordings(path, tmp_path / "report.json", pool)
    assert report["failures"] and not pool.calls and report["ac_wrong"] == 0
    frozen = report["manifest"]["rows"]
    assert len(frozen) == len(rows) and all(r["errors"] for r in frozen[:6])
    assert frozen[0]["split"] == "unknown" and frozen[0]["label"] is None
    assert "orphan.txt" in report["manifest"]["unlisted_files"]
    assert report["sessions"][0]["counts"] == {"unusable": 11}


def test_power_off_collision_blocks_demo_and_one_remote_has_no_backup(tmp_path):
    path = tmp_path / "inputs"
    path.mkdir()
    rows = collection(path, alter=lambda label, press: 22 if label == "power_off" else label)
    write_manifest(path, rows)
    report = R.evaluate_recordings(path, tmp_path / "report.json", InspectPool())
    assert report["failures"] and report["sessions"][0]["pass"]
    assert not report["sessions"][0]["range_controls_pass"]
    assert "no backup" in report["note"] and report["demo_choice"] == "CALL BUTTON"


def test_empty_folder_and_output_protection(tmp_path):
    path = tmp_path / "empty"
    path.mkdir()
    result = R.evaluate_recordings(path, tmp_path / "score.json", InspectPool())
    assert result["status"] == "NOT DONE" and result["demo_choice"] == "UNDECIDED" and result["failures"]
    with pytest.raises(ValueError):
        R.evaluate_recordings(path, path / "manifest.csv", InspectPool())


def test_wrong_synthetic_prediction_cannot_be_hidden_by_an_unusable_heldout():
    bad = {"status": "PREDICTED", "parts": ["0"], "profile": {}}
    result = E.score_synthetic(bad, ["1"], [R.parse_dump(dump([1, 2, 3]))])
    assert result["outcome"] == "wrong" and result["expected"] == ["1"] and result["predicted"] == ["0"]
    assert result["target_presses"]
    assert E.score_synthetic(bad, None, [])["outcome"] == "error"


def test_reused_sequence_control_reaches_the_duplicate_check():
    from polyglot.predict import solve

    case, = ((training, target) for name, training, target in E.control_cases(11)
             if name == "reused press sequence")
    result = solve(*case)
    assert result["status"] == "ABSTAIN"
    assert result["reason"] == "The same capture was used more than once."
    training, target = case
    incomplete = {t: [{k: v for k, v in raw.items() if k != "ev"} for raw in pair]
                  for t, pair in training.items()}
    assert solve(incomplete, target)["reason"] == "Captures are missing their order or timing details."


def test_sony_digit_collection_is_separate_from_the_ac_choice(tmp_path):
    path = tmp_path / "sony"
    path.mkdir()
    rows = []
    for digit in range(1, 10):
        bits = format(digit, "04b") + "10110011"
        for press in (1, 2):
            name = f"digit-{digit}-{press}.log"
            (path / name).write_bytes(dump(sony(bits), "SONY"))
            rows.append(dict(session="S1", remote="TV1", model="fixture", type="sony",
                             button=str(digit), temperature="", press=press, mode="", fan="",
                             power="", settings="", file=name))
    write_manifest(path, rows)
    pool = InspectPool()
    result = R.evaluate_recordings(path, tmp_path / "report.json", pool)
    session = result["sessions"][0]
    assert session["counts"] == {"taught": 4, "right": 5} and session["pass"]
    assert result["failures"] == [] and result["passing_ac_remotes"] == []
    assert result["demo_choice"] == "UNDECIDED"
    training, targets = pool.calls[0]
    assert set(training) == {1, 2, 4, 9} and targets == [3, 5, 6, 7, 8]
    assert all(r["repeat_count"] == 2 for r in result["manifest"]["rows"])


def test_uncertain_settings_do_not_become_confirmed_settings(tmp_path):
    path = tmp_path / "inputs"
    path.mkdir()
    rows = collection(path)
    rows[0]["mode"] = "?"
    write_manifest(path, rows)
    pool = InspectPool()
    report = R.evaluate_recordings(path, tmp_path / "scores.json", pool)
    assert not pool.calls and report["failures"] and report["manifest"]["rows"][0]["errors"]
