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
         str(src / "app/finale_usb.cpp"), str(src / "polyglot/messages.cpp"),
         f"-I{src.parent / 'include'}", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
         *(str(src / "polyglot" / f"{name}.cpp") for name in modules), "-o", str(binary)],
        check=True, timeout=60,
    )
    result = subprocess.run([binary], check=True, capture_output=True, text=True, timeout=10)
    event, reply, error, progress, second = map(json.loads, result.stdout.splitlines())
    assert reply == {"ev": "reply", "seq": 1}
    assert error == {"ev": "error", "error": "capture_loss"}
    from polyglot.protocol import validate_event
    assert validate_event(progress)["request_id"] == "0000123400000001" and progress["stage"] == "heard"
    assert validate_event(second)["seq"] == 2
    assert event["ev"] == "raw" and event["seq"] == 1
    assert event["timings"] == [500, 600, 700]
    assert event["boot"] == "a" * 32 and event["experiment"] == "b" * 32
    assert event["overflow"] is False and event["capture_loss"] is False

    for mode in ("healthy", "loss"):
        result = subprocess.run([binary, mode], check=True, capture_output=True, text=True, timeout=10)
        *raws, stop, decoded = map(json.loads, result.stdout.splitlines())
        assert [validate_event(raw)["seq"] for raw in raws] == [1, 2, 3, 4]
        assert all(raw["timings"] == [500, 600, 700] for raw in raws)
        assert stop == {"ev": "reply", "seq": 5 if mode == "loss" else 4,
                        "capture_loss": mode == "loss"}
        assert validate_event(decoded)["code"] == {"proto": "NEC", "bits": 32, "value": "0x20DF10EF"}
