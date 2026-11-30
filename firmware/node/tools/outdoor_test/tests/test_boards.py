import unittest
from types import SimpleNamespace

import boards

EXPECTED = boards.read_expected_config()
KNOWN = boards.read_known_nodes()
NODE_A, NODE_B = "C1E2B70C", "C1E2B358"


def fi_line(node, role, **over):
    kv = {
        "fw": boards.read_fw_version(), "proto": "0x02", "field": "field-1", "node": node, "role": role, "armed": "0",
        "radio": "1", "oled": "1", "freq_mhz": "%.3f" % EXPECTED["freq_mhz"], "bw_khz": "%.1f" % EXPECTED["bw_khz"],
        "sf": EXPECTED["sf"], "cr": EXPECTED["cr"], "preamble": EXPECTED["preamble"], "crc": EXPECTED["crc"],
        "sync": hex(EXPECTED["sync"]), "tx_min": EXPECTED["tx_min"], "tx_max": EXPECTED["tx_max"],
        "tx_init": EXPECTED["tx_init"], "tx_ceiling": EXPECTED["tx_ceiling"], "approved": "1", "tx_enabled": "1",
        "duty_enf_permille": EXPECTED["duty_enf_permille"], "duty_reg_permille": EXPECTED["duty_reg_permille"],
        "window_ms": EXPECTED["window_ms"], "max_packet": EXPECTED["max_packet"], "ping_ms": 10000, "jitter_ms": 1000,
    }
    kv.update(over)
    return "FI " + " ".join(f"{k}={v}" for k, v in kv.items())


class FakeSerial:
    """Replies like a DriveLink board. mode: field | legacy | silent."""

    def __init__(self, mode, fi=None, role="A"):
        self.mode, self.fi, self.role = mode, fi, role
        self.out = b""
        self.written = []
        self.closed = False

    def reset_input_buffer(self):
        pass

    def write(self, data):
        self.written.append(data)
        if self.mode == "field" and b"/info" in data:
            self.out += (self.fi + "\r\n").encode()
        if self.mode in ("field", "legacy") and b"/stats" in data:
            self.out += f"[   100 ms] STATS node {self.role} txFrames 0\r\n".encode()

    def read(self, n):
        data, self.out = self.out[:n], self.out[n:]
        return data

    def close(self):
        self.closed = True


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        self.t += 0.25   # every look at the clock "costs" time, so a silent port times out
        return self.t


def comports(*items):
    def fn():
        return [SimpleNamespace(device=d, description=desc, vid=vid, pid=1, serial_number=None) for d, desc, vid in items]
    return fn


def run(boards_map, ports=None, cp=None, **kw):
    """boards_map: {device: FakeSerial}."""
    def open_fn(dev):
        if dev not in boards_map:
            raise OSError(f"could not open port {dev}")
        return boards_map[dev]
    return boards.run_preflight(ports=ports, open_fn=open_fn, comports=cp, probe_timeout_s=2.0, clock=Clock(), **kw)


class SourceConfigTests(unittest.TestCase):
    def test_expected_config_is_read_from_the_firmware_source(self):
        self.assertEqual(EXPECTED["freq_mhz"], 866.0)
        self.assertEqual((EXPECTED["bw_khz"], EXPECTED["sf"], EXPECTED["cr"], EXPECTED["preamble"]), (125.0, 7, 5, 8))
        self.assertEqual((EXPECTED["tx_min"], EXPECTED["tx_max"]), (-9, 0))
        self.assertEqual(EXPECTED["max_packet"], 64)
        self.assertEqual(EXPECTED["duty_enf_permille"], 20)

    def test_known_nodes(self):
        self.assertEqual(KNOWN, {NODE_A: "A", NODE_B: "B"})

    def test_source_matches_the_indoor_baseline(self):
        checks = boards.check_source_vs_baseline(EXPECTED, boards.load_baseline())
        self.assertTrue(all(c.ok for c in checks), [c for c in checks if not c.ok])


class DiscoveryTests(unittest.TestCase):
    def test_bluetooth_and_non_usb_ports_are_skipped(self):
        cp = comports(("COM3", "Standard Serial over Bluetooth link (COM3)", None),
                      ("COM9", "Silicon Labs CP210x USB to UART Bridge", 0x10C4),
                      ("COM12", "Mystery GPS", 0x1234))
        found = boards.list_candidate_ports(comports=cp)
        self.assertEqual([p.device for p in found], ["COM9"])
        found_all = boards.list_candidate_ports(all_ports=True, comports=cp)
        self.assertEqual([p.device for p in found_all], ["COM12", "COM9"])


class PreflightTests(unittest.TestCase):
    def two_boards(self, **over_b):
        return {"COM7": FakeSerial("field", fi_line(NODE_A, "A"), "A"),
                "COM4": FakeSerial("field", fi_line(NODE_B, "B", **over_b), "B")}

    cp = staticmethod(comports(("COM4", "CP210x", 0x10C4), ("COM7", "CP210x", 0x10C4)))

    def test_both_boards_ready_whatever_the_port_numbers(self):
        pf = run(self.two_boards(), cp=self.cp)
        self.assertEqual(pf.state, "READY", pf.problems)
        self.assertEqual(pf.boards["A"].port, "COM7")      # identified by node ID, not by port order
        self.assertEqual(pf.boards["B"].port, "COM4")
        self.assertEqual(pf.missing, [])

    def test_port_numbers_may_change_between_runs(self):
        m = {"COM21": FakeSerial("field", fi_line(NODE_B, "B"), "B"), "COM3": FakeSerial("field", fi_line(NODE_A, "A"), "A")}
        pf = run(m, cp=comports(("COM3", "CP210x", 0x10C4), ("COM21", "CP210x", 0x10C4)))
        self.assertEqual((pf.state, pf.boards["A"].port, pf.boards["B"].port), ("READY", "COM3", "COM21"))

    def test_nothing_connected_is_waiting_and_names_both_boards(self):
        pf = run({}, cp=comports())
        self.assertEqual(pf.state, "WAITING")
        self.assertEqual(len(pf.missing), 2)
        self.assertTrue(any(NODE_A in m for m in pf.missing) and any(NODE_B in m for m in pf.missing))

    def test_one_board_missing_is_waiting_and_names_it(self):
        pf = run({"COM7": FakeSerial("field", fi_line(NODE_A, "A"), "A")}, cp=comports(("COM7", "CP210x", 0x10C4)))
        self.assertEqual(pf.state, "WAITING")
        self.assertEqual(pf.missing, [f"node B ({NODE_B})"])
        self.assertIn("MISSING: node B", boards.format_preflight(pf))

    def test_silent_port_is_reported_not_guessed(self):
        m = {"COM7": FakeSerial("field", fi_line(NODE_A, "A"), "A"), "COM4": FakeSerial("silent")}
        pf = run(m, cp=self.cp)
        self.assertEqual(pf.state, "WAITING")
        self.assertTrue(any("COM4" in w for w in pf.warnings))

    def test_unopenable_port_is_a_warning(self):
        pf = run({"COM7": FakeSerial("field", fi_line(NODE_A, "A"), "A")}, cp=self.cp)   # COM4 raises on open
        self.assertEqual(pf.state, "WAITING")
        self.assertTrue(any("COM4" in w and "cannot open" in w for w in pf.warnings))

    def test_legacy_firmware_blocks_because_it_cannot_be_held_silent(self):
        m = {"COM7": FakeSerial("legacy", role="A"), "COM4": FakeSerial("field", fi_line(NODE_B, "B"), "B")}
        pf = run(m, cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("WITHOUT field mode" in p for p in pf.problems))

    def test_unknown_node_blocks(self):
        m = self.two_boards()
        m["COM4"] = FakeSerial("field", fi_line("DEADBEEF", "B"), "B")
        pf = run(m, cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("DEADBEEF" in p for p in pf.problems))

    def test_same_node_on_two_ports_blocks(self):
        m = {"COM7": FakeSerial("field", fi_line(NODE_A, "A"), "A"), "COM4": FakeSerial("field", fi_line(NODE_A, "A"), "A")}
        pf = run(m, cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")

    def test_wrong_frequency_blocks(self):
        pf = run(self.two_boards(freq_mhz="868.100"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("freq_mhz" in p for p in pf.problems))

    def test_power_above_the_ceiling_blocks(self):
        pf = run(self.two_boards(tx_max="14"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("ceiling" in p for p in pf.problems))

    def test_weakened_duty_cap_blocks(self):
        pf = run(self.two_boards(duty_enf_permille="25"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("2% firmware airtime cap" in p for p in pf.problems))

    def test_board_that_is_already_armed_blocks(self):
        pf = run(self.two_boards(armed="1"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")
        self.assertTrue(any("DISARMED" in p for p in pf.problems))

    def test_tx_disabled_firmware_blocks_a_range_test(self):
        pf = run(self.two_boards(tx_enabled="0"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")

    def test_firmware_version_mismatch_blocks(self):
        pf = run(self.two_boards(fw="9.9"), cp=self.cp)
        self.assertEqual(pf.state, "BLOCKED")

    def test_explicit_ports_override_discovery(self):
        pf = run(self.two_boards(), ports=["COM7", "COM4"], cp=comports())
        self.assertEqual(pf.state, "READY")

    def test_preflight_only_asks_for_info_and_stats_never_arm(self):
        m = self.two_boards()
        run(m, cp=self.cp)
        for s in m.values():
            blob = b"".join(s.written)
            self.assertIn(b"/info", blob)
            self.assertNotIn(b"/arm", blob)
            self.assertTrue(s.closed)

    def test_summary_text_does_not_claim_hardware_validation(self):
        pf = run(self.two_boards(), cp=self.cp)
        text = boards.format_preflight(pf)
        self.assertIn("no hardware validation is claimed", text)
        self.assertIn("no RF has been transmitted", text)


if __name__ == "__main__":
    unittest.main()
