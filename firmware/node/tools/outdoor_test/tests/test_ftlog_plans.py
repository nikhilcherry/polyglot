import unittest

import ftlog
import plans


class FtLogTests(unittest.TestCase):
    def test_full_row(self):
        r = ftlog.parse_ft("FT,20,C1E2B358,C1E2B70C,PKT,PONG,777,RX,-65.5,11.75,,,,142,OK")
        self.assertEqual((r.board_ms, r.node, r.peer, r.type, r.seq, r.dir), (20, "C1E2B358", "C1E2B70C", "PONG", 777, "RX"))
        self.assertEqual((r.rssi_dbm, r.snr_db, r.lat_ms, r.status), (-65.5, 11.75, 142, "OK"))

    def test_empty_fields_are_none_not_zero(self):
        r = ftlog.parse_ft("FT,1234,C1E2B70C,,PKT,PING,,TX,,,,,,,TX")
        self.assertIsNone(r.peer)
        self.assertIsNone(r.seq)
        self.assertIsNone(r.rssi_dbm)
        self.assertIsNone(r.lat_ms)
        self.assertIsNone(r.tx_dbm)

    def test_zero_is_kept_as_zero(self):
        r = ftlog.parse_ft("FT,5,C1E2B70C,,PKT,PING,0,TX,,,0,,,,TX")
        self.assertEqual(r.seq, 0)
        self.assertEqual(r.tx_dbm, 0)

    def test_malformed_rows_return_none(self):
        for bad in ("FT,1,2,3", "FT,abc,N,,PKT,,,,,,,,,,OK", "hello", "", "FT,1,C1E2B70C,,PKT,PING,xx,TX,,,,,,,TX",
                    "FT," + "," * 20):
            self.assertIsNone(ftlog.parse_ft(bad), bad)

    def test_malformed_status_with_colon(self):
        r = ftlog.parse_ft("FT,9,C1E2B70C,,PKT,,,RX,-90.0,-3.00,,,,,MALFORMED:BadMagic")
        self.assertEqual(r.status, "MALFORMED:BadMagic")

    def test_kv_lines(self):
        fi = ftlog.parse_fi("FI fw=0.2 proto=0x02 field=field-1 node=C1E2B70C role=A armed=0 sync=0x12 peer=")
        self.assertEqual(fi["node"], "C1E2B70C")
        self.assertIsNone(fi["peer"])
        self.assertEqual(ftlog.to_int(fi["sync"]), 0x12)
        self.assertIsNone(ftlog.parse_fi("FS a=b"))
        self.assertIsNone(ftlog.parse_fi("FI broken"))
        self.assertEqual(ftlog.parse_fc("FC cmd=arm result=ok armed=1")["armed"], "1")


class PlanTests(unittest.TestCase):
    def test_scenario_b_has_the_requested_checkpoints(self):
        p = plans.build_plan("B")
        self.assertEqual([s.distance_m for s in p.segments], [5, 10, 20, 30, 50, 75, 100, 150, 200])
        self.assertTrue(p.segments[-1].optional)
        self.assertFalse(p.segments[0].optional)

    def test_scenario_c_needs_a_constant_distance(self):
        with self.assertRaises(ValueError):
            plans.build_plan("C")
        p = plans.build_plan("C", fixed_distance_m=30)
        self.assertEqual({s.distance_m for s in p.segments}, {30})
        conds = [s.condition for s in p.segments]
        for need in ("LOS", "PARTIAL_OBSTRUCTION", "WALL_BUILDING", "VEGETATION", "LOS_ANT_HORIZONTAL", "LOS_REPEAT"):
            self.assertIn(need, conds)

    def test_scenario_d_carries_the_safety_notice(self):
        p = plans.build_plan("d")
        self.assertIn("PRIVATE", p.safety_notice)
        self.assertIn("No public roads", p.safety_notice)

    def test_scenario_e_is_between_10_and_30_minutes_by_default(self):
        p = plans.build_plan("E")
        self.assertTrue(600 <= p.total_dwell_s() <= 1800)

    def test_unknown_scenario(self):
        with self.assertRaises(ValueError):
            plans.build_plan("Z")

    def test_segment_ids_are_unique(self):
        for sc in "ABCDE":
            p = plans.build_plan(sc, fixed_distance_m=20)
            ids = [s.segment_id for s in p.segments]
            self.assertEqual(len(ids), len(set(ids)))


if __name__ == "__main__":
    unittest.main()
