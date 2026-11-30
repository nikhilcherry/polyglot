from pathlib import Path
import subprocess


def test_adapter_defers_channel_scan_until_header_expires(tmp_path):
    here = Path(__file__).resolve().parent
    node = here.parents[1] / "firmware/node"
    binary = tmp_path / "header"
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
        f"-I{here / 'radio_stub'}", f"-I{node / 'src'}", f"-I{node / 'include'}",
        here / "radio_header.cpp", node / "src/transport/lora_transport.cpp", "-o", binary,
    ], check=True)
    subprocess.run([binary], check=True)
