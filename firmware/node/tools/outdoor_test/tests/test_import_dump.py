"""Standalone-run import: capture parsing, time anchoring, MARK -> segments, honest warnings.
All data here is SYNTHETIC (made up with a known answer)."""
import tempfile
import unittest
from pathlib import Path

import analyse
import import_dump

BASE = 1_800_000_000.0
A_NODE, B_NODE = "C1E2B70C", "C1E2B358"


def row(ms, node, peer, typ, seq, d, rssi=None, snr=None, status="OK", kind="PKT", tx=None):
    f = lambda v: "" if v is None else str(v)  # noqa: E731
    return f"FT,{ms},{node},{f(peer)},{kind},{f(typ)},{f(seq)},{f(d)},{f(rssi)},{f(snr)},{f(tx)},,,,{status}"


def capture_text(host_begin, uptime, node, rows, overwritten=0, skipped=0, with_end=True):
    L = [(host_begin, f"FD begin node={node} storage=RAM persisted=0 rows={len(rows)} overwritten={overwritten} "
                      f"total={len(rows) + overwritten} uptime_ms={uptime} capacity=1200")]
    L += [(host_begin + 0.01 + i * 0.001, r) for i, r in enumerate(rows)]
    if with_end:
        L.append((host_begin + 1.0, f"FD end rows={len(rows)} skipped={skipped}"))
    return "".join(f"{ts:.6f}\t{t}\n" for ts, t in L)


def make_pair(tmp, lose_b_hears=(), marks=(100, 110, 120, 130), a_extra_rows=()):
    """A boots at t=0, B at t=20 s. Frames at known true times; A's MARK clicks at `marks`."""
    a_rows, b_rows = [], []
    for m, t in enumerate(marks, 1):
        a_rows.append(row(int(t * 1000), A_NODE, None, None, m, None, status="MARK", kind="STATE"))
    seq_a, seq_b = 100, 4000
    for seg, t0 in enumerate((101, 121)):
        for i in range(5):
            t = t0 + i
            a_rows.append(row(int(t * 1000), A_NODE, None, "PING", seq_a, "TX", tx=-3, status="TX"))
            if (seg, i) not in lose_b_hears:
                b_rows.append(row(int((t + 0.003 - 20) * 1000), B_NODE, A_NODE, "PING", seq_a, "RX", -80.0, 6.0))
            seq_a += 1
            tb = t + 0.5
            b_rows.append(row(int((tb - 20) * 1000), B_NODE, None, "PING", seq_b, "TX", tx=-3, status="TX"))
            a_rows.append(row(int((tb + 0.003) * 1000), A_NODE, B_NODE, "PING", seq_b, "RX", -82.0, 5.0))
            seq_b += 1
    a_rows += list(a_extra_rows)
    a_rows.sort(key=lambda r: int(r.split(",")[1]))
    b_rows.sort(key=lambda r: int(r.split(",")[1]))
    a = Path(tmp) / "A.dump"
    b = Path(tmp) / "B.dump"
    a.write_text(capture_text(BASE + 200, 200_000, A_NODE, a_rows), encoding="utf-8")
    b.write_text(capture_text(BASE + 260, 240_000, B_NODE, b_rows), encoding="utf-8")
    return a, b


class ParseTests(unittest.TestCase):
    def test_anchor_places_rows_on_the_pc_clock(self):
        self.assertAlmostEqual(import_dump.anchor(BASE + 200, 200_000, 100_000), BASE + 100)

    def test_capture_problems_are_reported(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "x.dump"
            p.write_text(capture_text(BASE, 1000, A_NODE, [row(1, A_NODE, None, "PING", 1, "TX", status="TX")],
                                      overwritten=7, skipped=3, with_end=True), encoding="utf-8")
            c = import_dump.parse_capture(p)
            self.assertTrue(any("ring wrapped: 7" in x for x in c["problems"]))
            self.assertTrue(any("3 event(s)" in x for x in c["problems"]))
            p.write_text(capture_text(BASE, 1000, A_NODE, [], with_end=False), encoding="utf-8")
            self.assertTrue(any("incomplete" in x for x in import_dump.parse_capture(p)["problems"]))
            p.write_text(f"{BASE}\tFD error=armed (disarm first)\n", encoding="utf-8")
            c = import_dump.parse_capture(p)
            self.assertIsNone(c["header"])
            self.assertTrue(any("FD error=armed" in x for x in c["problems"]))

    def test_segment_spec_parsing(self):
        s = import_dump.parse_segments(["B-5m:5", "C-30m-WALL:30:WALL_BUILDING"], "B")
        self.assertEqual((s[0]["distance_m"], s[0]["condition"]), (5.0, "LOS"))
        self.assertEqual(s[1]["condition"], "WALL_BUILDING")
        with self.assertRaises(ValueError):
            import_dump.parse_segments(["nonsense"], "B")


class ConvertTests(unittest.TestCase):
    def test_standalone_run_goes_through_the_normal_analysis(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = make_pair(td, lose_b_hears={(0, 2)})
            res = import_dump.convert(a, b, Path(td) / "data", "B", import_dump.parse_segments(["B-5m:5", "B-10m:10"], "B"))
            self.assertEqual(res["segments"], 2)
            r = analyse.analyse_data(res["raw_dir"])
            seg = {s["segment_id"]: s for s in r["segments"]}
            self.assertEqual(set(seg), {"B-5m", "B-10m"})
            self.assertEqual(seg["B-5m"]["distance_m"], 5.0)
            first_b_hears_a = seg["B-5m"]["directions"]["B_hears_A"]      # frames A sent in segment 1: 5, B heard 4
            self.assertEqual((first_b_hears_a["frames_sent"], first_b_hears_a["frames_received"]), (5, 4))
            self.assertEqual(seg["B-5m"]["directions"]["A_hears_B"]["frames_received"], 5)
            second = seg["B-10m"]["directions"]["B_hears_A"]
            self.assertEqual((second["frames_sent"], second["frames_received"]), (5, 5))
            self.assertEqual(r["meta"]["standalone"], True)
            self.assertEqual(r["data_quality"]["clock_sync"]["status"], "SYNCED")

    def test_time_base_is_reconstructed_within_milliseconds(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = make_pair(td)
            res = import_dump.convert(a, b, Path(td) / "data", "B", import_dump.parse_segments(["B-5m:5", "B-10m:10"], "B"))
            r = analyse.analyse_data(res["raw_dir"])
            tx_a = next(e for e in r["events"] if e["role"] == "A" and e["direction"] == "TX" and e["segment_id"] == "B-5m")
            self.assertAlmostEqual(tx_a["host_epoch"], BASE + 101, delta=0.01)
            rx_b = next(e for e in r["events"] if e["role"] == "B" and e["direction"] == "RX" and e["seq"] == tx_a["seq"])
            self.assertAlmostEqual(rx_b["host_epoch"], BASE + 101.003, delta=0.01)   # B booted 20 s later: still aligned

    def test_odd_marks_and_count_mismatch_are_warned_not_hidden(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = make_pair(td, marks=(100, 110, 120))
            res = import_dump.convert(a, b, Path(td) / "data", "B", import_dump.parse_segments(["B-5m:5", "B-10m:10"], "B"))
            self.assertEqual(res["segments"], 1)
            text = " ".join(res["problems"])
            self.assertIn("odd number of MARK clicks (3)", text)
            self.assertIn("1 complete mark pair(s) but 2 segment(s)", text)

    def test_a_refused_dump_cannot_be_converted(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = make_pair(td)
            a.write_text(f"{BASE}\tFD error=armed (disarm first)\n", encoding="utf-8")
            with self.assertRaises(ValueError):
                import_dump.convert(a, b, Path(td) / "data", "B", [])

    def test_report_for_a_standalone_run_states_ram_and_warnings(self):
        import export_report
        with tempfile.TemporaryDirectory() as td:
            a, b = make_pair(td, marks=(100, 110, 120))
            res = import_dump.convert(a, b, Path(td) / "data", "B", import_dump.parse_segments(["B-5m:5"], "B"))
            md = export_report.export(Path(td) / "data", res["test_id"]).read_text(encoding="utf-8")
            self.assertIn("Standalone run", md)
            self.assertIn("RAM (volatile; persisted=0)", md)
            self.assertIn("no wall clock", md)


class FakeDumpSerial:
    def __init__(self, reply):
        self.out = reply
        self.written = []

    def reset_input_buffer(self):
        pass

    def write(self, data):
        self.written.append(data)

    def read(self, n):
        d, self.out = self.out[:n], self.out[n:]
        return d

    def close(self):
        pass


class CaptureTests(unittest.TestCase):
    def test_capture_sends_only_dump_and_saves_timestamped_lines(self):
        lines = (f"FD begin node={A_NODE} storage=RAM persisted=0 rows=1 overwritten=0 total=1 uptime_ms=5000 capacity=1200\n"
                 + row(100, A_NODE, None, "PING", 1, "TX", status="TX") + "\nFS ms=5000 node=x\nFD end rows=1 skipped=0\n")
        ser = FakeDumpSerial(lines.encode())
        with tempfile.TemporaryDirectory() as td:
            res = import_dump.capture("COM9", Path(td) / "a.dump", 5, open_fn=lambda p: ser)
            self.assertTrue(res["complete"])
            self.assertEqual(b"".join(ser.written), b"\n/dump\n")
            saved = (Path(td) / "a.dump").read_text().splitlines()
            self.assertEqual(len(saved), 3)                           # FS lines are not part of the dump
            float(saved[0].split("\t")[0])

    def test_capture_reports_a_refusal(self):
        ser = FakeDumpSerial(b"FD error=armed (disarm first: exporting would stall measurements)\n")
        with tempfile.TemporaryDirectory() as td:
            res = import_dump.capture("COM9", Path(td) / "a.dump", 5, open_fn=lambda p: ser)
            self.assertFalse(res["complete"])
            self.assertIn("armed", res["error"])


if __name__ == "__main__":
    unittest.main()
