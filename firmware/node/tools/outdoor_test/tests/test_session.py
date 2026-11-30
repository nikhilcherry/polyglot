import json
import queue
import tempfile
import time
import unittest
from pathlib import Path

import plans
import session


class BoardSerial:
    """Pretends to be a field-firmware board: acknowledges /arm and /disarm, logs what it was sent."""

    def __init__(self, ack=True, fail_after=None):
        self.q = queue.Queue()
        self.writes = []
        self.ack = ack
        self.fail_after = fail_after
        self.closed = False

    def write(self, data):
        text = data.decode().strip()
        self.writes.append(text)
        if text == "/arm" and self.ack:
            self.q.put(b"FC cmd=arm result=ok armed=1\r\n")
        elif text == "/disarm" and self.ack:
            self.q.put(b"FC cmd=disarm result=ok armed=0\r\n")

    def read(self, n):
        if self.fail_after is not None and len(self.writes) >= self.fail_after:
            raise OSError("device disconnected")
        try:
            return self.q.get(timeout=0.005)
        except queue.Empty:
            return b""

    def close(self):
        self.closed = True

    def push(self, line):
        self.q.put((line + "\r\n").encode())


class FakeTime:
    def __init__(self, t=1_800_000_000.0):
        self.t = t

    def clock(self):
        return self.t

    def sleep(self, dt):
        self.t += dt
        time.sleep(0.003)       # let the reader threads run


def make(tmp, plan, serials, **kw):
    ft = FakeTime()
    links = {}
    for role, ser in serials.items():
        link = session.BoardLink(role, "C1E2B70C" if role == "A" else "C1E2B358", f"COM{role}", ser,
                                 Path(tmp) / "raw" / "T1" / f"{role}.log", clock=ft.clock)
        link.start()
        links[role] = link
    answers = kw.pop("answers", None)
    it = iter(answers) if answers is not None else None

    def fake_input(prompt):
        return next(it) if it is not None else ""
    fs = session.FieldSession(Path(tmp), "T1", plan, links, session.normalise_metadata({"test_id": "T1"}),
                              clock=ft.clock, sleep=ft.sleep, input_fn=fake_input, print_fn=lambda *_: None, **kw)
    return fs, links, ft


def stop(links):
    for l in links.values():
        l.stop()


class ConfirmTests(unittest.TestCase):
    def test_only_the_exact_phrase_arms(self):
        for ans, expect in (("ARM", True), (" ARM ", True), ("arm", False), ("yes", False), ("", False), ("ARMED", False)):
            self.assertEqual(session.confirm_arm(lambda _p, a=ans: a, lambda *_: None), expect, ans)

    def test_notice_names_the_open_regulatory_questions(self):
        shown = []
        session.confirm_arm(lambda _p: "no", shown.append)
        text = "\n".join(shown)
        self.assertIn("does NOT show that outdoor transmission is lawful", text)
        self.assertIn("equipment-approval", text)
        self.assertIn("possession-authorisation", text)


class MetadataTests(unittest.TestCase):
    def test_nothing_is_guessed(self):
        meta = session.normalise_metadata({"site": "Field 1", "nodes": {"A": {"antenna_gain_dbi": ""}}})
        self.assertEqual(meta["site"], "Field 1")
        self.assertEqual(meta["weather"], "UNKNOWN")
        self.assertEqual(meta["nodes"]["A"]["antenna_gain_dbi"], "UNKNOWN")
        self.assertEqual(meta["nodes"]["B"]["antenna_type"], "UNKNOWN")

    def test_collect_blank_answers_are_unknown(self):
        meta = session.collect_metadata(lambda _p: "", lambda *_: None)
        self.assertEqual(meta["site"], "UNKNOWN")
        self.assertEqual(meta["nodes"]["B"]["antenna_gain_dbi"], "UNKNOWN")

    def test_test_ids_are_unique_and_structured(self):
        a, b = session.new_test_id("b", 1_800_000_000), session.new_test_id("b", 1_800_000_000)
        self.assertNotEqual(a, b)
        self.assertTrue(a.startswith("OT-20") and "-B-" in a)


class LinkTests(unittest.TestCase):
    def test_raw_log_is_timestamped_and_records_host_commands(self):
        with tempfile.TemporaryDirectory() as td:
            ser = BoardSerial()
            fs, links, ft = make(td, plans.build_plan("A"), {"A": ser})
            ser.push("FT,1,C1E2B70C,,PKT,PING,1,TX,,,0,1,1,,TX")
            ser.push("FS ms=5000 node=C1E2B70C state=CONNECTED rssi_in=-60.0")
            links["A"].send("/info")
            time.sleep(0.1)
            stop(links)
            lines = (Path(td) / "raw" / "T1" / "A.log").read_text(encoding="utf-8").splitlines()
            self.assertTrue(any(l.split("\t")[1].startswith("FT,1,") for l in lines))
            self.assertTrue(any(l.split("\t")[1] == "#HOST> /info" for l in lines))
            self.assertEqual(links["A"].ft_rows, 1)
            self.assertEqual(links["A"].last_fs["state"], "CONNECTED")
            float(lines[0].split("\t")[0])

    def test_bad_ft_lines_are_counted(self):
        with tempfile.TemporaryDirectory() as td:
            ser = BoardSerial()
            fs, links, ft = make(td, plans.build_plan("A"), {"A": ser})
            ser.push("FT,garbage")
            time.sleep(0.1)
            stop(links)
            self.assertEqual(links["A"].parse_errors, 1)

    def test_arm_requires_acknowledgement(self):
        with tempfile.TemporaryDirectory() as td:
            good, silent = BoardSerial(), BoardSerial(ack=False)
            fs, links, ft = make(td, plans.build_plan("A"), {"A": good, "B": silent})
            self.assertTrue(session.set_armed(links["A"], True, sleep=ft.sleep))
            self.assertFalse(session.set_armed(links["B"], True, sleep=ft.sleep))
            stop(links)


class SessionTests(unittest.TestCase):
    def short_plan(self):
        p = plans.build_plan("B", distances=[5, 10], dwell_s=3)
        return p

    def test_normal_run_arms_then_disarms_and_records_markers(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(), BoardSerial()
            # answers per segment: [Enter, distance, orientation, condition note, segment note]
            fs, links, ft = make(td, self.short_plan(), {"A": a, "B": b}, probe_interval_s=1.0, status_interval_s=100,
                                 answers=["", "", "", "", "", "", "", "", "", ""])
            status = fs.run()
            stop(links)
            self.assertEqual(status, "completed")
            for ser in (a, b):
                self.assertEqual(ser.writes[0], "/arm")
                self.assertEqual(ser.writes[-1], "/disarm")
            self.assertTrue(any(w.startswith("pA") for w in a.writes))     # probes alternate between boards
            self.assertTrue(any(w.startswith("pB") for w in b.writes))
            recs = [json.loads(l) for l in (Path(td) / "raw" / "T1" / "markers.jsonl").read_text().splitlines()]
            kinds = [r["type"] for r in recs]
            self.assertEqual(kinds.count("segment_start"), 2)
            self.assertEqual(kinds.count("segment_end"), 2)
            self.assertEqual(kinds.count("armed"), 2)
            self.assertEqual(kinds.count("disarmed"), 2)
            first = next(r for r in recs if r["type"] == "segment_start")
            self.assertEqual(first["distance_m"], 5.0)
            meta = json.loads((Path(td) / "raw" / "T1" / "meta.json").read_text())
            self.assertEqual(meta["status"], "completed")

    def test_probes_are_skipped_while_the_duty_limiter_is_high(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(), BoardSerial()
            fs, links, ft = make(td, plans.build_plan("A", dwell_s=3), {"A": a, "B": b}, probe_interval_s=0.5, status_interval_s=100)
            a.push("FS ms=1 node=C1E2B70C state=CONNECTED duty_ppm=16000")
            time.sleep(0.1)
            fs.run()
            stop(links)
            self.assertFalse(any(w.startswith("p") and w != "/disarm" for w in a.writes + b.writes))
            self.assertIn("probe_skipped_duty", (Path(td) / "raw" / "T1" / "markers.jsonl").read_text())

    def test_arm_not_acknowledged_aborts_without_running_any_segment(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(), BoardSerial(ack=False)
            fs, links, ft = make(td, self.short_plan(), {"A": a, "B": b})
            status = fs.run()
            stop(links)
            self.assertEqual(status, "aborted")
            recs = (Path(td) / "raw" / "T1" / "markers.jsonl").read_text()
            self.assertNotIn("segment_start", recs)
            self.assertIn("/disarm", a.writes)                 # the board that DID arm is told to stop

    def test_ctrl_c_during_a_segment_still_disarms(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(), BoardSerial()
            fs, links, ft = make(td, self.short_plan(), {"A": a, "B": b})
            calls = {"n": 0}
            real_sleep = ft.sleep

            def interrupting_sleep(dt):
                calls["n"] += 1
                if calls["n"] > 8:
                    raise KeyboardInterrupt
                real_sleep(dt)
            fs.sleep = interrupting_sleep
            status = fs.run()
            stop(links)
            self.assertEqual(status, "aborted")
            self.assertEqual(a.writes[-1], "/disarm")
            self.assertEqual(b.writes[-1], "/disarm")
            recs = [json.loads(l) for l in (Path(td) / "raw" / "T1" / "markers.jsonl").read_text().splitlines()]
            end = [r for r in recs if r["type"] == "segment_end"]
            self.assertTrue(end and end[-1]["aborted"])

    def test_lost_serial_connection_aborts_and_disarms_the_other_board(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(fail_after=2), BoardSerial()
            fs, links, ft = make(td, self.short_plan(), {"A": a, "B": b}, probe_interval_s=0.5)
            status = fs.run()
            stop(links)
            self.assertEqual(status, "aborted")
            self.assertEqual(b.writes[-1], "/disarm")

    def test_optional_checkpoint_can_be_skipped(self):
        with tempfile.TemporaryDirectory() as td:
            a, b = BoardSerial(), BoardSerial()
            plan = plans.build_plan("B", distances=[150, 200], dwell_s=2)
            fs, links, ft = make(td, plan, {"A": a, "B": b}, answers=["", "", "", "", "", "s"])
            status = fs.run()
            stop(links)
            self.assertEqual(status, "completed")
            recs = (Path(td) / "raw" / "T1" / "markers.jsonl").read_text()
            self.assertIn("segment_skipped", recs)


if __name__ == "__main__":
    unittest.main()
