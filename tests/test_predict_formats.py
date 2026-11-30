"""Profile, framing, matcher and digest formats, including the shared vectors."""
import copy
import hashlib
import json
import random
from pathlib import Path

import pytest

import polyglot
from polyglot import predict

ROOT = Path(__file__).resolve().parents[1]
VECTORS = ROOT / "tests" / "vectors"
FRAME = json.loads((VECTORS / "frame-v1.json").read_text())
MATCHER = json.loads((VECTORS / "matcher-v1.json").read_text())
HASH = json.loads((VECTORS / "hash-v1.json").read_text())
SINGLE = FRAME["profiles"]["single"]
GOOD = FRAME["cases"][0]["raw"]


def test_this_worktree_is_under_test():
    assert Path(polyglot.__file__).resolve().parent == ROOT / "polyglot"


# --- Framing ---------------------------------------------------------------

@pytest.mark.parametrize("case", FRAME["cases"], ids=lambda case: case["name"])
def test_shared_frame_vectors(case):
    profile = FRAME["profiles"][case["profile"]]
    if case["expected"] is None:
        with pytest.raises(ValueError):
            predict.frame(case["raw"], profile)
    else:
        assert predict.frame(case["raw"], profile) == case["expected"]


@pytest.mark.parametrize("change", [
    {"overflow": 0}, {"overflow": None}, {"timings": []}, {"timings": [1] * 1024},
    {"timings": [500.0]}, {"timings": [True]}, {"timings": [0]}, {"timings": [-5]},
    {"timings": [2**32]}, {"timings": "500"}, {"capture_loss": True},
    {"capture_loss": 0}, {"ev": "rx"}, {"temperature": 25},
])
def test_invalid_raw_events_are_refused(change):
    with pytest.raises(ValueError):
        predict.frame({**GOOD, **change}, SINGLE)


@pytest.mark.parametrize("missing", ["timings", "overflow"])
def test_required_raw_fields(missing):
    raw = {k: v for k, v in GOOD.items() if k != missing}
    with pytest.raises(ValueError):
        predict.frame(raw, SINGLE)


def test_frame_windows_are_inclusive():
    for index, accepted, refused in (
            (2, (400, 650), (399, 651)),    # data mark
            (3, (380, 680), (379, 681)),    # zero space
            (5, (1200, 1700), (1199, 1701)),  # one space
            (0, (3500, 4500), (3499, 4501)),  # header mark
            (8, (400, 650), (399, 651))):   # stop mark
        for value in accepted + refused:
            timings = list(GOOD["timings"])
            timings[index] = value
            raw = {"timings": timings, "overflow": False}
            if value in accepted:
                assert predict.frame(raw, SINGLE) == ["011"]
            else:
                with pytest.raises(ValueError):
                    predict.frame(raw, SINGLE)


def test_trailing_idle_is_not_silently_removed():
    raw = {"timings": GOOD["timings"] + [49_999], "overflow": False}
    with pytest.raises(ValueError):
        predict.frame(raw, SINGLE)


def test_optional_final_stop_mark():
    profile = copy.deepcopy(SINGLE)
    profile["parts"][0]["stop"] = False
    raw = {"timings": GOOD["timings"][:-1], "overflow": False}
    assert predict.frame(raw, profile) == ["011"]
    with pytest.raises(ValueError):
        predict.frame(GOOD, profile)


# --- Profile validation ----------------------------------------------------

def _edit(path, value):
    def change(profile):
        target = profile
        for key in path[:-1]:
            target = target[key]
        target[path[-1]] = value
    return change


@pytest.mark.parametrize("change", [
    _edit(["version"], 2), _edit(["version"], True), _edit(["extra"], 1),
    _edit(["mark"], [0, 650]), _edit(["mark"], [650, 400]), _edit(["mark"], [400.0, 650]),
    _edit(["mark"], [400]), _edit(["gap"], [4200, 2**32]),
    _edit(["zero"], [380, 1100]),            # guard band too narrow
    _edit(["one"], [700, 800]),              # guard band too narrow
    _edit(["gap"], [1700, 12000]),           # touches the one window
    _edit(["gap"], [4200, 50000]),           # reaches the idle time
    _edit(["parts"], []), _edit(["parts", 0, "bits"], 0),
    _edit(["parts", 0, "bits"], 513), _edit(["parts", 0, "bits"], True),
    _edit(["parts", 0, "stop"], 1), _edit(["parts", 0, "extra"], 1),
    _edit(["parts", 0, "header"], [[3500, 4500]]),
    _edit(["parts", 0, "header"], [[0, 0], [0, 0]]),
    _edit(["parts"], [{"bits": 3, "header": None, "stop": True}] * 9),
    _edit(["parts"], [{"bits": 300, "header": None, "stop": True}] * 2),
    _edit(["parts"], [{"bits": 3, "header": None, "stop": False},
                      {"bits": 3, "header": None, "stop": True}]),
    # 512 bits fit, but their 1025 timings don't.
    _edit(["parts"], [{"bits": 512, "header": None, "stop": True}]),
])
def test_invalid_profiles_are_refused(change):
    profile = copy.deepcopy(SINGLE)
    change(profile)
    with pytest.raises(ValueError):
        predict.validate_profile(profile)
    with pytest.raises(ValueError):
        predict.frame(GOOD, profile)
    with pytest.raises(ValueError):
        predict.encode_matcher(profile, [(18, ["011"])])


def test_guard_band_boundary_is_inclusive():
    profile = {**copy.deepcopy(SINGLE), "zero": [400, 600], "one": [725, 1700]}
    predict.validate_profile(profile)  # exactly 500 / 4
    profile["one"] = [724, 1700]
    with pytest.raises(ValueError):
        predict.validate_profile(profile)


def test_center_ratio_is_checked_separately_from_the_guard_band():
    profile = {**copy.deepcopy(SINGLE), "zero": [1000, 1000], "one": [1499, 1500]}
    with pytest.raises(ValueError, match="similar"):
        predict.validate_profile(profile)
    profile["one"] = [1500, 1500]
    predict.validate_profile(profile)


# --- Profile learning ------------------------------------------------------

def _capture(parts, header=(4400, 2200), zero=550, one=1650, gap=8000, mark=550,
             rng=None, jitter=0.03):
    out = []
    for number, part in enumerate(parts):
        if number:
            out.append(gap)
        out += header or ()
        for bit in part:
            out += (mark, one if bit == "1" else zero)
        out.append(mark)
    if rng:
        out = [max(1, round(rng.gauss(x, x * jitter))) for x in out]
    return {"timings": out, "overflow": False}


def test_learned_profile_is_exact_and_integer_only():
    profile = predict.make_profile([_capture(["0110"]), _capture(["1001"])])
    assert profile == {
        "version": 1, "mark": [413, 687], "zero": [413, 687], "one": [1238, 2062],
        "gap": [4124, 49999],
        "parts": [{"bits": 4, "header": [[3300, 5500], [1650, 2750]], "stop": True}],
    }
    # It must survive JSON unchanged, with no tuples or floats.
    assert json.loads(json.dumps(profile)) == profile


def test_learned_multipart_profile_frames_new_noisy_captures():
    rng = random.Random(4)
    parts = ["01101", "1100101001", "0011"]
    profile = predict.make_profile([_capture(parts, rng=rng) for _ in range(6)])
    assert [p["bits"] for p in profile["parts"]] == [5, 10, 4]
    for _ in range(20):
        assert predict.frame(_capture(parts, rng=rng), profile) == parts


def test_headerless_profile():
    profile = predict.make_profile([_capture(["0110"], header=None)])
    assert profile["parts"][0]["header"] is None
    assert predict.frame(_capture(["1010"], header=None), profile) == ["1010"]


def test_close_spaces_use_narrower_windows():
    profile = predict.make_profile([_capture(["011010"], zero=600, one=960)])
    assert profile["zero"][1] * 4 < 600 * 5
    predict.validate_profile(profile)
    # Below 1.5 times, the two values aren't separable.
    with pytest.raises(ValueError):
        predict.make_profile([_capture(["011010"], zero=600, one=890)])


def _with(index, value):
    raw = _capture(["01100110"])
    raw["timings"][index] = value
    return raw


@pytest.mark.parametrize("captures", [
    None, [], [None], [{"timings": [500], "overflow": False}],
    [_capture(["0000"])],                        # only one bit value
    [_capture(["1111"])],
    [_capture(["0110"]), _capture(["0000"])],    # a capture missing one value
    [_capture(["0110"]), _capture(["01100"])],   # different lengths
    [_capture(["011", "01101"]), _capture(["01101", "011"])],  # different parts
    [{**_capture(["0110"]), "overflow": True}],
    [{"timings": _capture(["0110"])["timings"] + [20000], "overflow": False}],
    [_capture(["01"] * 9)],                      # too many parts
    [_capture(["01", "01"], gap=50_000)],        # gap reaches the idle time
    [_with(5, 900)],                             # space between zero and one
    [_with(4, 4000)],                            # header mark inside a part
    [_with(4, 750)],                             # uncertain data mark
    [_with(18, 4000)],                           # wrong stop mark
])
def test_unsupported_training_is_refused(captures):
    with pytest.raises(ValueError):
        predict.make_profile(captures)


def test_unstable_header_and_gap_are_refused():
    with pytest.raises(ValueError, match="header"):
        predict.make_profile([_capture(["0110"], header=(x, 2200))
                              for x in (4400, 4400, 6000)])
    with pytest.raises(ValueError, match="gap"):
        predict.make_profile([_capture(["011", "011"], gap=x)
                              for x in (8000, 8000, 12000)])


def test_distinct_separator_clusters_cannot_share_one_gap_window():
    raw = _capture(["011", "011", "011"])
    separators = [i for i, duration in enumerate(raw["timings"]) if duration == 8000]
    raw["timings"][separators[1]] = 18000
    with pytest.raises(ValueError, match="gap"):
        predict.make_profile([raw])


# --- Matcher ---------------------------------------------------------------

def _rows():
    return [(t, parts) for t, parts in MATCHER["rows"]]


def test_shared_matcher_vector():
    payload = predict.encode_matcher(FRAME["profiles"][MATCHER["profile"]], _rows())
    assert payload.hex() == MATCHER["hex"]
    assert hashlib.sha256(payload).hexdigest() == MATCHER["sha256"]
    profile, rows = predict.decode_matcher(payload)
    assert profile == SINGLE and rows == _rows()


@pytest.mark.parametrize("rows", [
    [], None, [(18, ["011"])] * 2,
    [(18, ["011"]), (19, ["011"])],      # the same signal at two temperatures
    [(19, ["100"]), (18, ["011"])],      # not ascending
    [(18, ["01"])], [(18, ["0110"])], [(18, ["01", "1"])], [(18, "011")],
    [(18, ["01x"])], [(18, [3])], [(True, ["011"])], [(18.0, ["011"])],
    [(32768, ["011"])], [(-32769, ["011"])], [(18,)],
    [(t, ["011"]) for t in range(17)],
])
def test_invalid_matcher_rows_are_refused(rows):
    with pytest.raises(ValueError):
        predict.encode_matcher(SINGLE, rows)


def test_every_truncation_and_extra_byte_is_refused():
    payload = bytes.fromhex(MATCHER["hex"])
    for end in range(len(payload)):
        with pytest.raises(ValueError):
            predict.decode_matcher(payload[:end])
    with pytest.raises(ValueError):
        predict.decode_matcher(payload + b"\0")


@pytest.mark.parametrize("offset,value", [
    (0, 0x51), (3, 2), (4, 0), (4, 9),
    (39, 0x07),   # unknown part flag
    (39, 0x02),   # header bounds without the header flag
    (56, 0), (56, 17),
    (59, 0x61),   # nonzero padding
    (61, 0x12),   # duplicate temperature
    (62, 0x60),   # duplicate signal
])
def test_noncanonical_payloads_are_refused(offset, value):
    payload = bytearray.fromhex(MATCHER["hex"])
    assert payload[offset] != value
    payload[offset] = value
    with pytest.raises(ValueError):
        predict.decode_matcher(bytes(payload))


def test_largest_matcher_round_trips():
    # Eight parts of 63 bits, 8 stop marks and 7 gaps use exactly 1023 timings.
    profile = copy.deepcopy(SINGLE)
    profile["parts"] = [{"bits": 63, "header": None, "stop": True} for _ in range(8)]
    rng = random.Random(1)
    rows = [(t, ["".join(rng.choice("01") for _ in range(63)) for _ in range(8)])
            for t in range(-2, 14)]
    payload = predict.encode_matcher(profile, rows)
    assert len(payload) <= 1246
    assert predict.decode_matcher(payload) == (profile, rows)


def test_decoder_requires_bytes():
    for bad in ("50474d01", None, b"", b"\0" * 1247):
        with pytest.raises(ValueError):
            predict.decode_matcher(bad)


# --- Digests ---------------------------------------------------------------

def test_shared_hash_vector():
    assert predict.canonical_json(HASH["record"]) == HASH["canonical"]
    assert predict.digest(HASH["record"]) == HASH["sha256"]


@pytest.mark.parametrize("bad", [1.0, float("nan"), {1: 2}, {"a": [0.5]}, {"a": {1}}, b"x"])
def test_canonical_json_refuses_other_types(bad):
    with pytest.raises(ValueError):
        predict.canonical_json(bad)
