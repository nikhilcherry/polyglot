import json
from pathlib import Path
import subprocess


def test_short_usb_writes_preserve_raw_line_and_node_fence(tmp_path):
    here = Path(__file__).resolve().parent
    src = here.parents[1] / "firmware/node/src"
    modules = ["frame", "matcher", "matcher_gate", "capture", "capture_decode", "capture_event"]
    binary = tmp_path / "capture_output"
    subprocess.run(
        ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wconversion", f"-I{src}",
         str(here / "capture_output.cpp"), str(src / "app/finale_capture.cpp"),
         *(str(src / "polyglot" / f"{name}.cpp") for name in modules), "-o", str(binary)],
        check=True, timeout=60,
    )
    result = subprocess.run([binary], check=True, capture_output=True, text=True, timeout=10)
    line, = result.stdout.splitlines()
    event = json.loads(line)
    assert event["ev"] == "raw" and event["seq"] == 1
    assert event["timings"] == [500, 600, 700]
    assert event["boot"] == "a" * 32 and event["experiment"] == "b" * 32
    assert event["overflow"] is False and event["capture_loss"] is False
