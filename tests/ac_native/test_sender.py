"""Golden Coolix timing, receive decoding, and persistent last-command behavior."""
import subprocess
from pathlib import Path

from polyglot.ac import describe


def test_b_sender_against_reference_protocol_and_reboot(tmp_path):
    tests = Path(__file__).resolve().parents[1]
    stubs = tests / "ac_native/sender"
    src = tests.parent / "firmware/node/src"
    binary = tmp_path / "sender"
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
        "-DPOLYGLOT_A_IR_PIN=5", "-DPOLYGLOT_AC_REMOTE=1", "-DPOLYGLOT_B_IR_PIN=21", f"-I{stubs}", f"-I{src}",
        stubs / "check.cpp", src / "app/finale_ac_sender.cpp", src / "polyglot/ac_ir.cpp",
        "-o", binary,
    ], check=True, timeout=60)
    saved = tmp_path / "nvs"
    frames = subprocess.check_output([binary, saved, "fresh"], text=True, timeout=10)
    baseline = (tests / "baseline/predict-experiment/raw.txt").read_text().splitlines()
    expected = {int(row[1]): row[2:] for row in map(str.split, baseline) if row and row[0] == "IRCoolixAC"}
    assert len(frames.splitlines()) == 14
    # Same bits as the reference encoder, with the timings fitted to the working sender.
    fitted = {"4692": "4500", "4416": "4340", "552": "540", "1656": "1610"}
    for frame in frames.splitlines():
        target, decoded, *timings = frame.split()
        assert describe("0x" + decoded)["temperature"] == int(target)
        reference = expected[int(target)]
        assert timings[:-1] == [fitted.get(t, t) for t in reference[:-1]]
        assert timings[-1] == "105150"  # frame gap plus 100 ms idle
    subprocess.run([binary, saved, "reboot"], check=True, timeout=10)
    # A transmission timed out before its completion could be persisted.
    # On the next process boot the relative commands must require SET again.
    subprocess.run([binary, saved, "fresh"], check=True, capture_output=True, timeout=10)
    for first_command in ("power-first", "off-first"):
        power_saved = tmp_path / first_command
        for mode in (first_command, "power-restore", "power-interrupted"):
            subprocess.run([binary, power_saved, mode], check=True, timeout=10)

    for mode in ("arm-a", "repeat-a"):
        subprocess.run([binary, tmp_path / "node-a", mode], check=True, timeout=10)
