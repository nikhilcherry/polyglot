"""End-to-end wiring of `run_test.py start` with fake boards (no hardware, no real serial)."""
import contextlib
import io
import json
import queue
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import boards
import run_test
from tests.test_boards import NODE_A, NODE_B, fi_line

ALL_WRITES = {}


class CliBoard:
    """Field-firmware stand-in: answers /info, /stats, /arm, /disarm and remembers every write."""

    def __init__(self, name, node, role, fi_over=None):
        self.name, self.q, self.writes, self.armed = name, queue.Queue(), [], False
        self.fi = fi_line(node, role, **(fi_over or {}))
        self.role = role
        ALL_WRITES[name] = self.writes

    def reset_input_buffer(self):
        pass

    def write(self, data):
        for text in data.decode().split("\n"):
            text = text.strip()
            if not text:
                continue
            self.writes.append(text)
            if text == "/info":
                self.q.put((self.fi + "\r\n").encode())
            elif text == "/stats":
                self.q.put(f"[ 1 ms] STATS node {self.role} txFrames 0\r\n".encode())
            elif text == "/arm":
                self.armed = True
                self.q.put(b"FC cmd=arm result=ok armed=1\r\n")
            elif text == "/disarm":
                self.armed = False
                self.q.put(b"FC cmd=disarm result=ok armed=0\r\n")

    def read(self, n):
        try:
            return self.q.get(timeout=0.01)
        except queue.Empty:
            return b""

    def close(self):
        pass


def run_cli(argv, answers, boards_by_port):
    it = iter(answers)
    out = io.StringIO()

    def fake_input(prompt=""):
        out.write(prompt + "\n")
        return next(it)

    def fake_open(port, *a, **k):
        if port not in boards_by_port:
            raise OSError("no such port")
        return boards_by_port[port]

    with mock.patch("builtins.input", fake_input), mock.patch.object(boards, "open_serial", fake_open), \
            mock.patch.object(run_test.sys.stdin, "isatty", return_value=True), contextlib.redirect_stdout(out):
        code = run_test.main(argv)
    return code, out.getvalue()


class StartCommandTests(unittest.TestCase):
    def setUp(self):
        ALL_WRITES.clear()
        self.tmp = tempfile.TemporaryDirectory()
        self.meta = Path(self.tmp.name) / "meta.json"
        self.meta.write_text(json.dumps({"site": "unit test"}))
        self.root = Path(self.tmp.name) / "data"

    def tearDown(self):
        self.tmp.cleanup()

    def argv(self, ports=("COM7", "COM4")):
        return ["start", "A", "--ports", *ports, "--distance", "3", "--dwell", "1", "--probe-interval", "0",
                "--meta", str(self.meta), "--data-root", str(self.root)]

    def boards(self):
        return {"COM7": CliBoard("A", NODE_A, "A"), "COM4": CliBoard("B", NODE_B, "B")}

    def test_missing_board_stops_in_waiting_and_never_asks_to_arm(self):
        code, out = run_cli(self.argv(("COM7", "COM9")), [], {"COM7": CliBoard("A", NODE_A, "A")})
        self.assertEqual(code, 2)
        self.assertIn("MISSING: node B", out)
        self.assertIn("WAITING", out)
        self.assertNotIn("/arm", ALL_WRITES["A"])
        self.assertNotIn("Type ARM", out)

    def test_wrong_confirmation_cancels_before_any_transmission(self):
        code, out = run_cli(self.argv(), ["yes"], self.boards())
        self.assertEqual(code, 3)
        self.assertIn("Cancelled before any transmission", out)
        for w in ALL_WRITES.values():
            self.assertNotIn("/arm", w)

    def test_blocked_board_never_reaches_the_arm_prompt(self):
        b = {"COM7": CliBoard("A", NODE_A, "A", {"freq_mhz": "868.100"}), "COM4": CliBoard("B", NODE_B, "B")}
        code, out = run_cli(self.argv(), [], b)
        self.assertEqual(code, 2)
        self.assertIn("BLOCKED", out)
        self.assertNotIn("/arm", ALL_WRITES["A"])

    def test_confirmed_run_arms_runs_disarms_and_writes_a_report(self):
        # answers: ARM, then for the single segment: in place, distance, orientation, condition note, segment note
        code, out = run_cli(self.argv(), ["ARM", "", "", "", "", ""], self.boards())
        self.assertEqual(code, 0, out)
        for name in ("A", "B"):
            w = ALL_WRITES[name]
            self.assertLess(w.index("/info"), w.index("/arm"))        # verified before arming
            self.assertEqual(w[-1], "/disarm")
        self.assertIn("REGULATORY NOTICE", out)
        runs = list((self.root / "raw").iterdir())
        self.assertEqual(len(runs), 1)
        meta = json.loads((runs[0] / "meta.json").read_text())
        self.assertEqual(meta["status"], "completed")
        self.assertEqual(meta["site"], "unit test")
        self.assertEqual(meta["weather"], "UNKNOWN")
        self.assertIn("arm_confirmed_utc", meta)
        self.assertTrue((self.root / "reports" / runs[0].name / "report.md").exists())
        report = (self.root / "reports" / runs[0].name / "report.md").read_text(encoding="utf-8")
        self.assertIn("NO DATA", report)        # the fake boards produced no packets: nothing is invented


if __name__ == "__main__":
    unittest.main()
