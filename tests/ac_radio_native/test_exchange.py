"""Drive A and B's AC radio state machines with a deterministic memory link."""
from pathlib import Path
import subprocess

import pytest


@pytest.mark.parametrize("flags", [[], ["-DPOLYGLOT_AC_WIRED"]], ids=["bluetooth", "wired"])
def test_exchange(tmp_path, flags):
    root = Path(__file__).resolve().parents[2]
    firmware = root / "firmware/node"
    binary = tmp_path / "exchange"
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DPOLYGLOT_AC_REMOTE", *flags, "-Wno-unused-function",
        f"-I{firmware}/src", f"-I{firmware}/include", str(firmware / "src/app/finale_ac_radio.cpp"),
        f"-I{firmware}/test", *(firmware / "src/link").glob("*.cpp"), *(firmware / "src/protocol").glob("*.cpp"),
        str(Path(__file__).with_name("check.cpp")), "-lcrypto", "-o", str(binary),
    ], check=True, timeout=60)
    subprocess.run([binary], check=True, timeout=10)
