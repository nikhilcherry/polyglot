"""Run both board roles against the DriveLink virtual medium. No radio or sockets."""
import json
from pathlib import Path
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[1]
NODE = ROOT / "firmware" / "node"


@pytest.mark.parametrize("local", [False, True], ids=["lora", "one_node"])
def test_light_transactions(tmp_path, local):
    executable = tmp_path / "lights"
    flags = ["-DPOLYGLOT_ONE_NODE=1"] if local else []
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags,
        "-I", str(NODE / "include"), "-I", str(NODE / "src"), "-I", str(NODE / "test"),
        ROOT / "tests/native/lights.cpp", NODE / "src/polyglot/messages.cpp",
        *sorted((NODE / "src/protocol").glob("*.cpp")), *sorted((NODE / "src/link").glob("*.cpp")),
        "-o", executable,
    ], check=True)
    v = json.loads((ROOT / "tests/vectors/lora-v1.json").read_text())
    subprocess.run([executable, v["fire_hex"], v["result_hex"], *v["invalid"]], check=True)
