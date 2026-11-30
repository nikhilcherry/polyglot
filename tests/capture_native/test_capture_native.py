"""Builds the real firmware capture code with the host g++ and tests it.

Needs no board, serial port or network. A missing compiler is a failure, not a skip.
"""

import hashlib
import json
import pathlib
import struct
import subprocess

import pytest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SRC = ROOT / "firmware" / "node" / "src"
VECTORS = ROOT / "tests" / "vectors"
MODULES = ["frame", "matcher", "matcher_gate", "capture", "capture_decode", "capture_event"]
FLAGS = [
    "-std=gnu++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wshadow", "-Wconversion",
    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
]

FRAME = json.loads((VECTORS / "frame-v1.json").read_text())
MATCHER = json.loads((VECTORS / "matcher-v1.json").read_text())
USB = json.loads((VECTORS / "usb-v1.json").read_text())
PGM = bytes.fromhex(MATCHER["hex"])


def build(directory, main):
    binary = directory / main.removesuffix(".cpp")
    sources = [str(SRC / "polyglot" / f"{name}.cpp") for name in MODULES]
    command = ["g++", *FLAGS, f"-I{SRC}", str(HERE / main), *sources, "-o", str(binary)]
    done = subprocess.run(command, capture_output=True, text=True, timeout=120)
    assert done.returncode == 0, done.stderr
    return binary


@pytest.fixture(scope="module")
def unit_binary(tmp_path_factory):
    return build(tmp_path_factory.mktemp("unit"), "test_capture.cpp")


@pytest.fixture(scope="module")
def cli(tmp_path_factory):
    binary = build(tmp_path_factory.mktemp("cli"), "vector_cli.cpp")

    def run(*lines):
        done = subprocess.run(
            [str(binary)], input="\n".join(lines) + "\n", capture_output=True, text=True, timeout=30
        )
        assert done.returncode == 0, done.stderr
        output = done.stdout.splitlines()
        assert len(output) == len(lines)
        return output

    return run


def profile_line(profile):
    numbers = [*profile["mark"], *profile["zero"], *profile["one"], *profile["gap"]]
    numbers.append(len(profile["parts"]))
    for part in profile["parts"]:
        header = part["header"]
        numbers += [part["bits"], int(header is not None), int(part["stop"])]
        numbers += [*header[0], *header[1]] if header else [0, 0, 0, 0]
    return "P " + " ".join(map(str, numbers))


def raw_line(op, raw):
    timings = raw["timings"]
    return " ".join(map(str, [op, int(raw["overflow"]), len(timings), *timings]))


def changed(profile, **fields):
    return {**json.loads(json.dumps(profile)), **fields}


def part(bits=3, header=None, stop=True):
    return {"bits": bits, "header": header, "stop": stop}


def test_cpp_unit_tests(unit_binary):
    done = subprocess.run([str(unit_binary)], capture_output=True, text=True, timeout=60)
    assert done.returncode == 0, done.stdout + done.stderr
    assert done.stdout.strip().endswith(" 0 failures")


@pytest.mark.parametrize("case", FRAME["cases"], ids=lambda case: case["name"])
def test_shared_frame_vectors(cli, case):
    profile = FRAME["profiles"][case["profile"]]
    expected = "rejected" if case["expected"] is None else " ".join(case["expected"])
    assert cli(profile_line(profile), raw_line("F", case["raw"])) == ["valid", expected]


def test_window_bounds_are_inclusive(cli):
    profile = FRAME["profiles"]["single"]
    base = [4000, 1800, 500, 500, 500, 1400, 500, 1400, 500]
    bounds = [(0, 3500, 4500), (1, 1500, 2200), (2, 400, 650), (3, 380, 680),
              (5, 1200, 1700), (8, 400, 650)]
    lines, expected = [profile_line(profile)], ["valid"]
    for index, lo, hi in bounds:
        for value, good in [(lo - 1, False), (lo, True), (hi, True), (hi + 1, False)]:
            timings = list(base)
            timings[index] = value
            lines.append(raw_line("F", {"timings": timings, "overflow": False}))
            expected.append("011" if good else "rejected")
    for value in (0, 2**32 - 1):
        lines.append(raw_line("F", {"timings": [value, *base[1:]], "overflow": False}))
        expected.append("rejected")
    assert cli(*lines) == expected


@pytest.mark.parametrize(
    "fields, valid",
    [
        ({}, True),
        ({"mark": [0, 650]}, False),
        ({"mark": [650, 400]}, False),
        ({"one": [600, 1700]}, False),  # overlaps zero
        ({"zero": [600, 600], "one": [749, 1200]}, False),  # guard band 149, needs 150
        ({"zero": [600, 600], "one": [750, 1200]}, True),
        ({"zero": [600, 600], "one": [750, 1049]}, False),  # centre ratio just under 1.5
        ({"zero": [600, 600], "one": [750, 1050]}, True),
        ({"gap": [1700, 12000]}, False),  # touches one
        ({"gap": [4200, 49999]}, True),
        ({"gap": [4200, 50000]}, False),  # reaches the capture idle limit
        ({"gap": [4200, 2**32 - 1]}, False),
        ({"parts": []}, False),
        ({"parts": [part()] * 8}, True),
        ({"parts": [part(bits=0)]}, False),
        ({"parts": [part(stop=False)]}, True),
        ({"parts": [part(stop=False), part()]}, False),  # no mark before the gap
        ({"parts": [part(header=[[0, 1], [1, 2]])]}, False),
        ({"parts": [part(bits=511, stop=True)]}, True),  # 1023 timings
        ({"parts": [part(bits=511, header=[[1, 2], [1, 2]])]}, False),  # 1025 timings
        ({"parts": [part(bits=512, stop=False)]}, False),  # 1024 timings
        ({"parts": [part(bits=513, stop=False)]}, False),
    ],
)
def test_profile_rules(cli, fields, valid):
    profile = changed(FRAME["profiles"]["single"], **fields)
    assert cli(profile_line(profile)) == ["valid" if valid else "invalid"]


def test_shared_matcher_vector(cli):
    assert hashlib.sha256(PGM).hexdigest() == MATCHER["sha256"]
    raws = {case["name"]: case["raw"] for case in FRAME["cases"]}
    good = raws["good"]["timings"]
    other = [4000, 1800, 500, 1400, 500, 500, 500, 500, 500]  # 100
    unknown = [4000, 1800, 500, 1400, 500, 1400, 500, 500, 500]  # 110: one changed bit
    lines = [
        "M " + PGM.hex(),
        raw_line("T", raws["good"]),
        raw_line("T", {"timings": other, "overflow": False}),
        raw_line("T", {"timings": unknown, "overflow": False}),
        raw_line("T", {"timings": good, "overflow": True}),
        raw_line("T", raws["two-parts"]),
        raw_line("T", raws["repeat-as-extra"]),
    ]
    rows = "rows " + " ".join(str(temperature) for temperature, _ in MATCHER["rows"])
    assert cli(*lines) == [rows, "18", "19", "none", "none", "none", "none"]


def test_multipart_matcher_requires_each_bit_and_boundary(cli):
    # Same windows and descriptor as the single-part example, repeated for both
    # three-bit parts of the normative double profile. 011 + 100 packs as 0x70.
    matcher = PGM[:4] + b"\x02" + PGM[5:56] + PGM[37:56] + bytes.fromhex("01 0012 70")
    raws = {case["name"]: case["raw"] for case in FRAME["cases"]}
    full = raws["two-parts"]["timings"]
    lines = ["M " + matcher.hex(), raw_line("T", raws["two-parts"]),
             raw_line("T", raws["good"]), raw_line("T", raws["same-total-wrong-boundary"])]
    for at in (3, 5, 7, 13, 15, 17):
        flipped = list(full)
        flipped[at] = 500 if flipped[at] == 1400 else 1400
        lines.append(raw_line("T", {"overflow": False, "timings": flipped}))
    assert cli(*lines) == ["rows 18", "18"] + ["none"] * (len(lines) - 2)


def test_every_truncated_matcher_is_rejected(cli):
    lines = ["M " + PGM[:length].hex() for length in range(1, len(PGM))]
    lines.append("M " + (PGM + b"\0").hex())
    assert set(cli(*lines)) == {"rejected"}


def test_invalid_matcher_fields_are_rejected(cli):
    # Offsets in the shared vector: 3 version, 4 parts, 5 windows, 37 descriptor,
    # 39 flags, 56 row count, 57 rows (a two-byte temperature and one data byte each).
    assert PGM[56] == 2 and len(PGM) == 57 + 2 * 3

    def patch(offset, data):
        return PGM[:offset] + data + PGM[offset + len(data):]

    bad = {
        "magic": patch(0, b"X"),
        "version": patch(3, b"\x02"),
        "no parts": patch(4, b"\x00"),
        "nine parts": patch(4, b"\x09"),
        "window order": patch(5, struct.pack(">II", 650, 400)),
        "zero bits": patch(37, b"\x00\x00"),
        "too many bits": patch(37, b"\xff\xff"),
        "unknown flag": patch(39, b"\x07"),
        "header bounds without a header": patch(39, b"\x02"),
        "no rows": patch(56, b"\x00"),
        "seventeen rows": patch(56, b"\x11"),
        "same temperature": patch(60, b"\x00\x12"),
        "descending temperature": patch(60, b"\x00\x11"),
        "negative after positive": patch(60, b"\xff\xff"),
        "padding": patch(59, b"\x61"),
        "duplicate signal": patch(62, b"\x60"),
    }
    results = cli(*("M " + data.hex() for data in bad.values()))
    assert dict(zip(bad, results)) == dict.fromkeys(bad, "rejected")
    # A negative temperature is fine when the order is right.
    assert cli("M " + patch(57, b"\xff\xfb").hex()) == ["rows -5 19"]


def test_failed_parse_leaves_nothing_to_match(cli):
    good = next(case["raw"] for case in FRAME["cases"] if case["name"] == "good")
    lines = ["M " + PGM.hex(), "M " + PGM[:-1].hex(), raw_line("T", good)]
    assert cli(*lines) == ["rows 18 19", "rejected", "none"]


def test_events_match_the_usb_contract(unit_binary):
    done = subprocess.run([str(unit_binary), "--events"], capture_output=True, text=True, timeout=30)
    assert done.returncode == 0, done.stderr
    raw_text, rx_text, rx_seq_text, loss_text, large_text = done.stdout.splitlines()
    by_type = {event["ev"]: event for event in USB["events"]}
    assert json.loads(raw_text) == by_type["raw"]
    assert json.loads(rx_text) == by_type["rx"]
    assert json.loads(rx_seq_text) == {**by_type["rx"], "seq": 1, "repeat": True}
    assert json.loads(loss_text) == by_type["error"]

    large = json.loads(large_text)
    assert large["timings"] == [2**32 - 1] * 1023
    assert large["seq"] == 2**32 - 1 and large["end_ms"] == 2**53 - 1
    assert len(large_text) + 1 <= 16384


def test_portable_code_has_no_arduino_dependency():
    for name in MODULES:
        for suffix in (".h", ".cpp"):
            text = (SRC / "polyglot" / (name + suffix)).read_text()
            assert "Arduino.h" not in text and "IRsend" not in text


def test_adapter_is_receive_only():
    text = (SRC / "polyglot" / "capture_gpio.cpp").read_text()
    for banned in ("IRsend", "digitalWrite", "ledcWrite", "OUTPUT", "rmt_", "delay("):
        assert banned not in text
    assert "pinMode(IR_RECEIVE_PIN, INPUT_PULLUP)" in text


def test_simulated_call_button_matches_hardware_decoder(cli):
    from polyglot.simremote import SimCallButton

    press = SimCallButton().frame()
    proto, bits, value = press.decoded["proto"], press.decoded["bits"], int(press.decoded["value"], 16)
    assert cli(raw_line("D", {"timings": press.timings, "overflow": False})) == [f"{proto} {bits} {value}"]
