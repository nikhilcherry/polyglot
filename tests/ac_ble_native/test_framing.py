from pathlib import Path
import subprocess


def test_ble_message_boundaries_and_indication_confirmations(tmp_path):
    source = Path(__file__).with_name("framing.cpp")
    firmware = source.parents[2] / "firmware/node/src"
    binary = tmp_path / "framing"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", f"-I{firmware}",
                    source, "-o", binary], check=True, timeout=30)
    subprocess.run([binary], check=True, timeout=10)
