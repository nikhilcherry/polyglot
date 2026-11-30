import csv
import json
import tempfile
import unittest
from pathlib import Path

import analyse
import export_report
from tests.synth import NODE, Synth


def build(root: Path) -> Path:
    """Two real segments plus one empty segment. All numbers below are known by construction."""
    s = Synth(root)
    # Segment 1: 5 m, everything delivered both ways.
    s.segment("B-5m", 0, 60, 5)
    for i in range(10):
        s.frame("A", 1 + i * 5, rssi=-60.0 - i * 0.0, snr=10.0)          # heard by B at -60
        s.frame("B", 2 + i * 5, rssi=-62.0, snr=9.0)                      # heard by A at -62
    # Segment 2: 50 m. A->B loses 3 of 10, B->A loses 1 of 10.
    s.segment("B-50m", 100, 160, 50)
    for i in range(10):
        s.frame("A", 101 + i * 5, delivered=(i not in (2, 5, 8)), rssi=-100.0 + i, snr=-2.0)
        s.frame("B", 102 + i * 5, delivered=(i != 4), rssi=-97.0, snr=-1.0)
    # A's round-trip and ACK latency samples in segment 2; a duplicate and two CRC errors at B.
    for i, lat in enumerate(range(100, 120)):                              # 100..119 ms, n=20
        s.ft("A", 130 + i * 0.1, NODE["B"], "PKT", "PONG", 9000 + i, "RX", -97.0, -1.0, None, None, None, lat, "OK")
    for lat in (200, 400, 900):
        s.ft("A", 140, None, "PKT", "TEXT", 77, "TX", None, None, None, None, None, lat, "DELIVERED")
    s.ft("B", 141, NODE["A"], "PKT", "PING", 5, "RX", -99.0, -2.0, None, None, None, None, "DUP")
    s.ft("B", 142, None, "PKT", None, None, "RX", None, None, None, None, None, None, "CRC_ERR")
    s.ft("B", 143, None, "PKT", None, None, "RX", None, None, None, None, None, None, "CRC_ERR")
    # Segment 3: marker exists but nothing was recorded -> must be reported as missing.
    s.segment("B-100m", 200, 260, 100)
    # Traffic between segments (walking to the next checkpoint) must not be counted.
    for i in range(5):
        s.frame("A", 70 + i, rssi=-70.0)
    return s.write()


class StatsTests(unittest.TestCase):
    def test_nearest_rank_percentile(self):
        v = list(range(1, 21))
        self.assertEqual(analyse.percentile_nearest_rank(v, 95), 19)
        self.assertEqual(analyse.percentile_nearest_rank(v, 50), 10)
        self.assertEqual(analyse.percentile_nearest_rank([7], 95), 7)
        self.assertIsNone(analyse.percentile_nearest_rank([], 95))

    def test_describe_empty_is_none_not_zero(self):
        d = analyse.describe([])
        self.assertEqual(d["n"], 0)
        self.assertIsNone(d["median"])
        self.assertIsNone(d["max"])

    def test_wilson_interval(self):
        self.assertIsNone(analyse.wilson_interval(0, 0))
        lo, hi = analyse.wilson_interval(10, 10)
        self.assertAlmostEqual(hi, 100.0, places=6)
        self.assertLess(lo, 100.0)
        lo, hi = analyse.wilson_interval(0, 10)
        self.assertAlmostEqual(lo, 0.0, places=6)
        lo, hi = analyse.wilson_interval(38, 40)           # the indoor chat result
        self.assertTrue(lo < 95.0 < hi)


class AnalysisTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.raw = build(Path(cls.tmp.name))
        cls.r = analyse.analyse_data(cls.raw)
        cls.seg = {s["segment_id"]: s for s in cls.r["segments"]}

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_close_range_is_perfect_in_both_directions(self):
        s = self.seg["B-5m"]
        for name in ("A_hears_B", "B_hears_A"):
            d = s["directions"][name]
            self.assertEqual((d["frames_sent"], d["frames_received"], d["frames_lost"]), (10, 10, 0))
            self.assertEqual(d["pdr_pct"], 100.0)

    def test_directions_are_measured_independently(self):
        s = self.seg["B-50m"]
        a_hears_b = s["directions"]["A_hears_B"]      # frames B sent, heard by A: 9 of 10
        b_hears_a = s["directions"]["B_hears_A"]      # frames A sent, heard by B: 7 of 10
        self.assertEqual((a_hears_b["frames_sent"], a_hears_b["frames_received"], a_hears_b["frames_lost"]), (10, 9, 1))
        self.assertEqual((b_hears_a["frames_sent"], b_hears_a["frames_received"], b_hears_a["frames_lost"]), (10, 7, 3))
        self.assertAlmostEqual(a_hears_b["pdr_pct"], 90.0)
        self.assertAlmostEqual(b_hears_a["pdr_pct"], 70.0)
        lo, hi = b_hears_a["pdr_ci95_pct"]
        self.assertTrue(lo < 70.0 < hi)

    def test_rssi_per_direction(self):
        s = self.seg["B-5m"]
        self.assertAlmostEqual(s["directions"]["A_hears_B"]["rssi_dbm"]["mean"], -62.0)
        self.assertAlmostEqual(s["directions"]["B_hears_A"]["rssi_dbm"]["mean"], -60.0)
        s2 = self.seg["B-50m"]
        self.assertEqual(s2["directions"]["A_hears_B"]["rssi_dbm"]["n"] >= 9, True)   # plus the PONG rows used for latency
        self.assertEqual(s2["directions"]["B_hears_A"]["rssi_dbm"]["n"], 7 + 0)       # DUP / CRC rows are not RSSI samples

    def test_traffic_between_segments_is_not_counted(self):
        self.assertEqual(self.seg["B-5m"]["directions"]["B_hears_A"]["frames_sent"], 10)
        outside = [e for e in self.r["events"] if e["segment_id"] is None]
        self.assertGreaterEqual(len(outside), 5)
        self.assertEqual(self.r["data_quality"]["rows_outside_segments"], len(outside))

    def test_latency_percentiles(self):
        a = self.seg["B-50m"]["latency"]["A"]
        rtt = a["ping_pong_rtt_ms"]
        self.assertEqual((rtt["n"], rtt["median"], rtt["p95"], rtt["max"]), (20, 109.5, 118, 119))
        ack = a["text_ack_ms"]
        self.assertEqual((ack["n"], ack["median"], ack["max"]), (3, 400, 900))

    def test_error_counters(self):
        e = self.seg["B-50m"]["rx_errors"]["B"]
        self.assertEqual((e["crc_errors"], e["duplicates"]), (2, 1))
        self.assertEqual(self.seg["B-50m"]["rx_errors"]["A"]["crc_errors"], 0)

    def test_tx_power_and_airtime(self):
        t = self.seg["B-5m"]["tx"]["A"]
        self.assertEqual(t["tx_power_dbm_values"], [-3])
        self.assertEqual(t["tx_frames"], 10)
        self.assertAlmostEqual(t["airtime_measured_ms"], 600.0)
        self.assertAlmostEqual(t["airtime_calculated_ms"], 520.0)

    def test_empty_segment_is_reported_as_missing_not_zero_loss(self):
        s = self.seg["B-100m"]
        d = s["directions"]["A_hears_B"]
        self.assertIsNone(d["pdr_pct"])
        self.assertIsNone(d["pdr_ci95_pct"])
        self.assertEqual(d["rssi_dbm"]["n"], 0)
        self.assertTrue(any("no frames transmitted" in m for m in s["missing"]))
        self.assertTrue(any("no latency samples" in m for m in s["missing"]))

    def test_clock_sync_recovers_the_known_offset(self):
        sync = self.r["data_quality"]["clock_sync"]
        self.assertEqual(sync["status"], "SYNCED")
        self.assertAlmostEqual(sync["offset_B_minus_A_ms"], 987_654 - 5_000, delta=2)
        self.assertAlmostEqual(sync["one_way_floor_ms"], 3.0, delta=1.0)
        a = next(e for e in self.r["events"] if e["role"] == "A" and e["direction"] == "TX" and e["segment_id"] == "B-5m")
        b = next(e for e in self.r["events"] if e["role"] == "B" and e["direction"] == "RX" and e["seq"] == a["seq"])
        self.assertAlmostEqual(b["t_ref_ms"] - a["t_ref_ms"], 3.0, delta=2)      # same frame, ~propagation apart

    def test_inferred_peer_is_labelled(self):
        tx = next(e for e in self.r["events"] if e["direction"] == "TX" and e["role"] == "A")
        self.assertEqual(tx["peer_id"], NODE["B"])
        self.assertEqual(tx["peer_source"], "inferred_two_node")
        rx = next(e for e in self.r["events"] if e["direction"] == "RX" and e["role"] == "B" and e["peer_id"])
        self.assertEqual(rx["peer_source"], "logged")

    def test_no_reboot_in_clean_data(self):
        self.assertEqual(self.r["data_quality"]["board_reboots_detected"], {"A": 0, "B": 0})


class OutputTests(unittest.TestCase):
    def test_csv_and_json_exports_mark_missing_explicitly(self):
        with tempfile.TemporaryDirectory() as td:
            build(Path(td))
            out = analyse.analyse_test(Path(td), "OT-SYNTH-0001")
            with open(out / "events.csv", encoding="utf-8") as fh:
                rows = list(csv.DictReader(fh))
            self.assertEqual(list(rows[0].keys()), analyse.EVENT_COLUMNS)
            ping_tx = next(r for r in rows if r["direction"] == "TX" and r["packet_type"] == "PING")
            self.assertEqual(ping_tx["rssi_dbm"], "")          # a TX row has no RSSI: empty, not 0
            self.assertEqual(ping_tx["latency_ms"], "")
            self.assertTrue(ping_tx["host_utc"].endswith("Z"))
            with open(out / "segments.csv", encoding="utf-8") as fh:
                segs = list(csv.DictReader(fh))
            self.assertEqual(len(segs), 6)                    # 3 segments x 2 directions
            empty = [r for r in segs if r["segment_id"] == "B-100m"]
            self.assertTrue(all(r["pdr_pct"] == "" and r["rssi_mean"] == "" for r in empty))
            self.assertTrue(all("no frames transmitted" in r["missing"] for r in empty))
            summary = json.loads((out / "summary.json").read_text(encoding="utf-8"))
            self.assertIsNone(next(s for s in summary["segments"] if s["segment_id"] == "B-100m")["directions"]["A_hears_B"]["pdr_pct"])
            self.assertEqual(json.loads((out / "sync.json").read_text())["status"], "SYNCED")


class RebootAndUnsyncedTests(unittest.TestCase):
    def test_board_reboot_is_detected_and_does_not_break_loading(self):
        with tempfile.TemporaryDirectory() as td:
            s = Synth(Path(td))
            s.segment("B-5m", 0, 100, 5)
            for i in range(6):
                s.frame("A", 1 + i, rssi=-60.0)
            s.ft("B", 50, None, "PKT", "PING", 1, "TX", None, None, -3, 1, 1, None, "TX")
            s.logs["B"].append((s.base + 60, "FT,500,%s,,PKT,PING,2,TX,,,-3,1,1,,TX" % NODE["B"]))   # millis() restarted
            r = analyse.analyse_data(s.write())
            self.assertEqual(r["data_quality"]["board_reboots_detected"]["B"], 1)

    def test_one_way_traffic_cannot_be_clock_synced(self):
        with tempfile.TemporaryDirectory() as td:
            s = Synth(Path(td))
            s.segment("B-5m", 0, 100, 5)
            for i in range(8):
                s.frame("A", 1 + i)
            r = analyse.analyse_data(s.write())
            self.assertEqual(r["data_quality"]["clock_sync"]["status"], "UNSYNCED")
            self.assertTrue(all(e["t_ref_ms"] is None for e in r["events"]))

    def test_garbage_lines_are_counted_and_skipped(self):
        with tempfile.TemporaryDirectory() as td:
            s = Synth(Path(td))
            s.segment("B-5m", 0, 100, 5)
            s.frame("A", 1)
            s.line("A", 2, "FT,not,a,row")
            s.line("A", 3, "random boot noise")
            r = analyse.analyse_data(s.write())
            self.assertEqual(r["data_quality"]["unparsed_ft_lines"]["A"], 1)

    def test_missing_board_log_is_reported(self):
        with tempfile.TemporaryDirectory() as td:
            s = Synth(Path(td))
            s.segment("B-5m", 0, 100, 5)
            s.ft("A", 1, None, "PKT", "PING", 1, "TX", None, None, -3, 1, 1, None, "TX")
            r = analyse.analyse_data(s.write())
            self.assertEqual(r["data_quality"]["boards_with_no_rows"], ["B"])


class ReportTests(unittest.TestCase):
    def test_report_and_plots_are_generated_and_flag_missing_data(self):
        with tempfile.TemporaryDirectory() as td:
            build(Path(td))
            path = export_report.export(Path(td), "OT-SYNTH-0001")
            md = path.read_text(encoding="utf-8")
            self.assertIn("NO DATA", md)
            self.assertIn("B-50m", md)
            self.assertIn("not** a range guarantee", md)
            self.assertIn("does **not** show regulatory compliance", md)
            self.assertIn("UNKNOWN", md)                       # antenna gain etc. were never entered
            self.assertIn("A hears B", md)
            self.assertTrue((path.parent / "report.html").exists())
            for name in ("rssi_vs_distance.png", "snr_vs_distance.png", "pdr_vs_distance.png", "latency_vs_distance.png"):
                self.assertTrue((path.parent / name).stat().st_size > 1000, name)
            self.assertTrue((Path(td) / "processed" / "OT-SYNTH-0001" / "segments.csv").exists())

    def test_report_for_a_session_with_no_segments(self):
        with tempfile.TemporaryDirectory() as td:
            Synth(Path(td)).write()
            md = export_report.export(Path(td), "OT-SYNTH-0001").read_text(encoding="utf-8")
            self.assertIn("No measurement segments were recorded: NO DATA", md)


if __name__ == "__main__":
    unittest.main()
