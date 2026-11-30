"""Exercise the laptop solver's actual upload bytes with the node's C++ matcher."""
import subprocess

from polyglot.predict import build_matcher, frame, solve
from polyglot.simremote import SimAC
from test_capture_native import build, profile_line, raw_line


def test_full_upload_matches_only_the_approved_range_and_settings(tmp_path):
    remote = SimAC()

    def capture(temperature, **settings):
        signal = remote.frame(temperature, **settings)
        return {"timings": signal.timings, "overflow": False}

    training = {t: [capture(t), capture(t)] for t in (18, 21, 28)}
    prediction = solve(training, 25)
    assert prediction["status"] == "PREDICTED", prediction
    matcher = build_matcher(training, 18, 23)
    profile = prediction["profile"]
    commands = [profile_line(profile), f"M {matcher.hex()}"]
    expected = ["valid", "rows 18 19 20 21 22 23"]
    for temperature in range(18, 29):
        actual = capture(temperature)
        parts = frame(actual, profile)
        if temperature == 25:
            assert parts == prediction["parts"]
        commands.extend([raw_line("F", actual), raw_line("T", actual)])
        expected.extend([" ".join(parts), str(temperature) if temperature < 24 else "none"])
    for settings in ({"mode": "heat"}, {"fan": 3}, {"power": False}):
        commands.append(raw_line("T", capture(22, **settings)))
        expected.append("none")

    binary = build(tmp_path, "vector_cli.cpp")
    completed = subprocess.run(
        [str(binary)], input="\n".join(commands) + "\n",
        text=True, capture_output=True, check=True, timeout=30,
    )
    assert completed.stdout.splitlines() == expected
