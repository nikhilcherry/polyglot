"""One field-test session: raw logging from both boards, arming, checkpoint markers.

The session never transmits by itself. RF only starts after the operator has typed the
explicit ARM confirmation (see confirm_arm) and the boards have acknowledged /arm; it is
switched off again (/disarm) when the session ends for ANY reason, including Ctrl-C.
"""
from __future__ import annotations

import json
import secrets
import threading
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Callable, Dict, List, Optional

import ftlog
from plans import Plan, Segment

UNKNOWN = "UNKNOWN"

REGULATORY_NOTICE = """\
REGULATORY NOTICE - read before arming
  * Successful indoor bench testing does NOT show that outdoor transmission is lawful.
  * The Indian equipment-approval and possession-authorisation questions are still open
    (docs/rf-regulatory-notes.md section 7). Transmit outdoors ONLY if you have confirmed
    the required permissions and equipment conditions.
  * The firmware airtime cap (2.0% of a 1 h window) and the 0 dBm conducted power ceiling stay
    enforced, but they are engineering limits, not proof of legal compliance.
  * Antenna gain and the radiated power of these boards are NOT known. Conducted dBm is not ERP.
  * Nothing here may be connected to vehicle controls or used on public roads."""

ARM_PHRASE = "ARM"

# PING+PONG alone is ~1.4% per node as the limiter charges it, against a 2.0% cap. Probes (extra TEXT
# + ACK) are only sent while every board's limiter figure is below this, so they never crowd out the
# heartbeat the test is measuring.
PROBE_DUTY_CEILING_PPM = 15000


def utc_iso(epoch: float) -> str:
    return datetime.fromtimestamp(epoch, tz=timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def new_test_id(scenario: str, now: Optional[float] = None) -> str:
    t = datetime.fromtimestamp(now if now is not None else time.time(), tz=timezone.utc)
    return f"OT-{t:%Y%m%d-%H%M%S}-{scenario.upper()}-{secrets.token_hex(2)}"


# ---- serial link to one board -------------------------------------------------------------

class BoardLink:
    """Reads one board's serial output in a thread and appends every line, stamped with the
    PC clock, to the raw log. Commands the PC sends are logged too (prefix '#HOST> ')."""

    def __init__(self, role: str, node: str, port: str, ser, raw_path: Path, clock: Callable[[], float] = time.time):
        self.role, self.node, self.port = role, node, port
        self.ser = ser
        self.clock = clock
        self.raw_path = raw_path
        raw_path.parent.mkdir(parents=True, exist_ok=True)
        self._fh = open(raw_path, "a", encoding="utf-8", newline="\n")
        self._lock = threading.Lock()
        self._alive = False
        self._thread: Optional[threading.Thread] = None
        self.error: Optional[str] = None
        self.lines = 0
        self.ft_rows = 0
        self.parse_errors = 0
        self.last_fs: Optional[dict] = None
        self.last_fi: Optional[dict] = None
        self.last_fc: Optional[dict] = None
        self._fc_seq = 0

    def start(self):
        self._alive = True
        self._thread = threading.Thread(target=self._reader, name=f"board-{self.role}", daemon=True)
        self._thread.start()

    def stop(self):
        self._alive = False
        if self._thread:
            self._thread.join(timeout=2.0)
        try:
            self.ser.close()
        except Exception:  # noqa: BLE001
            pass
        with self._lock:
            self._fh.close()

    def _log(self, text: str):
        with self._lock:
            if self._fh.closed:
                return
            self._fh.write(f"{self.clock():.6f}\t{text}\n")
            self._fh.flush()

    def _handle(self, text: str):
        self.lines += 1
        self._log(text)
        if text.startswith("FT,"):
            if ftlog.parse_ft(text) is None:
                self.parse_errors += 1
            else:
                self.ft_rows += 1
        elif text.startswith("FS "):
            fs = ftlog.parse_fs(text)
            if fs is not None:
                self.last_fs = fs
        elif text.startswith("FI "):
            fi = ftlog.parse_fi(text)
            if fi is not None:
                self.last_fi = fi
        elif text.startswith("FC "):
            fc = ftlog.parse_fc(text)
            if fc is not None:
                self.last_fc = fc
                self._fc_seq += 1

    def _reader(self):
        buf = b""
        try:
            while self._alive:
                chunk = self.ser.read(1024)
                if not chunk:
                    continue
                buf += chunk
                *lines, buf = buf.split(b"\n")
                for raw in lines:
                    self._handle(raw.decode(errors="replace").rstrip("\r"))
        except Exception as exc:  # noqa: BLE001 - e.g. the USB cable was pulled
            self.error = f"{type(exc).__name__}: {exc}"
            self._log(f"#HOST> serial error: {self.error}")

    def send(self, line: str):
        self._log(f"#HOST> {line}")
        self.ser.write((line + "\n").encode())

    @property
    def fc_count(self) -> int:
        return self._fc_seq

    def wait_fc(self, before: int, timeout_s: float = 3.0, sleep: Callable[[float], None] = time.sleep) -> Optional[dict]:
        """Waits for an FC reply newer than `before` (a previous fc_count). None on timeout."""
        waited = 0.0
        while waited < timeout_s:
            if self._fc_seq > before:
                return self.last_fc
            sleep(0.05)
            waited += 0.05
        return None

    def command(self, line: str, timeout_s: float = 3.0, sleep: Callable[[float], None] = time.sleep) -> Optional[dict]:
        """Sends a /command and returns the FC reply, or None on timeout."""
        before = self._fc_seq
        self.send(line)
        return self.wait_fc(before, timeout_s, sleep)


# ---- metadata ---------------------------------------------------------------------------------

SITE_FIELDS = [
    ("site", "Site / location name"),
    ("operator", "Operator name"),
    ("weather", "Weather (sky, rain, humidity)"),
    ("temperature_c", "Temperature, deg C"),
    ("wind", "Wind"),
    ("terrain", "Terrain / surroundings (open field, buildings, trees ...)"),
    ("distance_method", "How distances are measured (tape, rangefinder, GPS ...)"),
]
NODE_FIELDS = [
    ("antenna_type", "antenna type/model"),
    ("antenna_gain_dbi", "antenna gain in dBi (UNKNOWN if not known - do not guess)"),
    ("mounting_height_m", "mounting height above ground, m"),
    ("orientation", "antenna orientation (vertical/horizontal/...)"),
    ("cable_adapter", "cable/adapter between board and antenna"),
    ("power_source", "power source (USB laptop / power bank ...)"),
    ("battery_status", "battery / power-bank status"),
]


def collect_metadata(input_fn: Callable[[str], str], print_fn: Callable[[str], None]) -> dict:
    """Interactive. Empty answer = UNKNOWN; nothing is guessed."""
    print_fn("\nSession details (press Enter for UNKNOWN; nothing is assumed):")
    meta: dict = {}
    for key, label in SITE_FIELDS:
        meta[key] = input_fn(f"  {label}: ").strip() or UNKNOWN
    meta["nodes"] = {}
    for role in ("A", "B"):
        node = {}
        for key, label in NODE_FIELDS:
            node[key] = input_fn(f"  Node {role} {label}: ").strip() or UNKNOWN
        meta["nodes"][role] = node
    meta["notes"] = input_fn("  Notes: ").strip()
    return meta


def normalise_metadata(meta: dict) -> dict:
    """Fills every expected field with UNKNOWN so reports always show what is missing."""
    out = dict(meta)
    for key, _ in SITE_FIELDS:
        out.setdefault(key, UNKNOWN)
    nodes = out.setdefault("nodes", {})
    for role in ("A", "B"):
        n = nodes.setdefault(role, {})
        for key, _ in NODE_FIELDS:
            if n.get(key) in (None, ""):
                n[key] = UNKNOWN
    out.setdefault("notes", "")
    return out


# ---- arming ---------------------------------------------------------------------------------

def confirm_arm(input_fn: Callable[[str], str], print_fn: Callable[[str], None]) -> bool:
    print_fn("\n" + REGULATORY_NOTICE)
    ans = input_fn(f"\nType {ARM_PHRASE} (capital letters) to START RF TRANSMISSION, anything else to cancel: ")
    return ans.strip() == ARM_PHRASE


def set_armed(link: BoardLink, armed: bool, timeout_s: float = 3.0, sleep: Callable[[float], None] = time.sleep) -> bool:
    reply = link.command("/arm" if armed else "/disarm", timeout_s, sleep)
    if reply is None:
        return False
    return reply.get("result") == "ok" and reply.get("armed") == ("1" if armed else "0")


# ---- the session ---------------------------------------------------------------------------------

class FieldSession:
    def __init__(self, data_root: Path, test_id: str, plan: Plan, links: Dict[str, BoardLink], meta: dict,
                 clock: Callable[[], float] = time.time, sleep: Callable[[float], None] = time.sleep,
                 input_fn: Callable[[str], str] = input, print_fn: Callable[[str], None] = print,
                 probe_interval_s: float = 30.0, status_interval_s: float = 10.0):
        self.data_root = data_root
        self.test_id = test_id
        self.plan = plan
        self.links = links
        self.meta = meta
        self.clock, self.sleep, self.input, self.print = clock, sleep, input_fn, print_fn
        self.probe_interval_s = probe_interval_s
        self.status_interval_s = status_interval_s
        self.raw_dir = data_root / "raw" / test_id
        self.raw_dir.mkdir(parents=True, exist_ok=True)
        self.markers_path = self.raw_dir / "markers.jsonl"
        self.completed: List[str] = []
        self._probe_n = 0

    # -- files
    def marker(self, kind: str, **fields):
        rec = {"type": kind, "t": self.clock(), "t_utc": utc_iso(self.clock()), **fields}
        with open(self.markers_path, "a", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(rec) + "\n")

    def write_meta(self, **extra):
        self.meta.update(extra)
        (self.raw_dir / "meta.json").write_text(json.dumps(self.meta, indent=2, sort_keys=True), encoding="utf-8")

    # -- running
    def arm_all(self) -> bool:
        for role in sorted(self.links):
            if not set_armed(self.links[role], True, sleep=self.sleep):
                self.print(f"Node {role} did not acknowledge /arm - aborting (disarming).")
                self.disarm_all()
                return False
            self.marker("armed", node=role)
        return True

    def disarm_all(self):
        """Switches RF off. Every board is told FIRST (so one slow or dead board cannot delay
        the others, and a second Ctrl-C cannot skip any), then the acknowledgements are checked."""
        before = {}
        for role in sorted(self.links):
            link = self.links[role]
            before[role] = link.fc_count
            try:
                link.send("/disarm")
            except Exception:  # noqa: BLE001 - cable may be gone; keep disarming the others
                pass
        for role in sorted(self.links):
            ok = False
            try:
                reply = self.links[role].wait_fc(before[role], 3.0, self.sleep)
                ok = reply is not None and reply.get("result") == "ok" and reply.get("armed") == "0"
            except (Exception, KeyboardInterrupt):  # noqa: BLE001
                ok = False
            self.marker("disarmed", node=role, acknowledged=ok)
            if not ok:
                self.print(f"WARNING: node {role} did not acknowledge /disarm - power it off to be sure it stops transmitting.")

    def _live_line(self, seg: Segment, elapsed: float) -> str:
        parts = [f"[{seg.segment_id} {int(elapsed):4d}/{seg.dwell_s}s]"]
        for role in sorted(self.links):
            fs = self.links[role].last_fs or {}
            parts.append(f"{role}: {fs.get('state', '-')} rssi {fs.get('rssi_in') or '-'} snr {fs.get('snr_in') or '-'} "
                         f"rx {fs.get('rx_ok', '-')} tx {fs.get('tx', '-')} dc {fs.get('duty_ppm', '-')}ppm")
        return "  ".join(parts)

    def _check_links(self):
        for role, link in self.links.items():
            if link.error:
                raise RuntimeError(f"node {role} on {link.port} lost its serial connection: {link.error}")

    def _probe(self):
        """Sends a short TEXT from one board (alternating) to collect ACK-latency samples."""
        for link in self.links.values():
            duty = ftlog.to_int((link.last_fs or {}).get("duty_ppm"))
            if duty is not None and duty > PROBE_DUTY_CEILING_PPM:
                self.marker("probe_skipped_duty", node=link.role, duty_ppm=duty)
                return
        roles = sorted(self.links)
        role = roles[self._probe_n % len(roles)]
        self._probe_n += 1
        self.links[role].send(f"p{role}{self._probe_n:03d}")

    def run_segment(self, seg: Segment) -> bool:
        self.print(f"\n--- {seg.segment_id}: {seg.label} ({seg.dwell_s} s) ---")
        if seg.instructions:
            self.print(seg.instructions)
        ans = self.input("Press Enter when in place" + (", 's' to skip" if seg.optional else "") + ", 'q' to end the session: ").strip().lower()
        if ans == "q":
            raise KeyboardInterrupt
        if ans == "s" and seg.optional:
            self.marker("segment_skipped", segment_id=seg.segment_id)
            return False

        details: dict = {}
        if seg.distance_m is not None:
            d = self.input(f"  Actual distance in metres [{seg.distance_m:g}]: ").strip()
            details["distance_m"] = float(d) if d else seg.distance_m
            details["planned_distance_m"] = seg.distance_m
        elif seg.movement != "stationary":
            s = self.input("  START distance in metres (blank = unknown): ").strip()
            details["distance_start_m"] = float(s) if s else None
        else:
            d = self.input("  Distance in metres (blank = unknown): ").strip()
            details["distance_m"] = float(d) if d else None
        orient = self.input(f"  Antenna orientation [{seg.orientation}]: ").strip() or seg.orientation
        details["orientation"] = orient
        cond_note = self.input(f"  Condition notes ({seg.condition}) (Enter for none): ").strip()
        details["condition_note"] = cond_note

        self.marker("segment_start", segment_id=seg.segment_id, scenario=seg.scenario, label=seg.label,
                    condition=seg.condition, movement=seg.movement, dwell_s=seg.dwell_s, **details)
        start = self.clock()
        next_status = start
        next_probe = start + (self.probe_interval_s if self.probe_interval_s > 0 else 1e18)
        aborted = False
        try:
            while True:
                now = self.clock()
                elapsed = now - start
                if elapsed >= seg.dwell_s:
                    break
                self._check_links()
                if now >= next_status:
                    self.print(self._live_line(seg, elapsed))
                    next_status = now + self.status_interval_s
                if now >= next_probe:
                    self._probe()
                    next_probe = now + self.probe_interval_s
                self.sleep(0.5)
        except BaseException:
            aborted = True
            raise
        finally:
            self.marker("segment_end", segment_id=seg.segment_id, aborted=aborted)
        if seg.movement != "stationary":
            e = self.input("  END distance in metres (blank = unknown): ").strip()
            self.marker("segment_detail", segment_id=seg.segment_id, distance_end_m=float(e) if e else None)
        note = self.input("  Notes for this segment (Enter for none): ").strip()
        if note:
            self.marker("segment_note", segment_id=seg.segment_id, note=note)
        self.completed.append(seg.segment_id)
        return True

    def run(self) -> str:
        """Returns 'completed' or 'aborted'. Always disarms."""
        status = "aborted"
        self.write_meta(started_utc=utc_iso(self.clock()), status="running", plan=[s.__dict__ for s in self.plan.segments])
        try:
            if not self.arm_all():
                return "aborted"
            for seg in self.plan.segments:
                self.run_segment(seg)
            status = "completed"
        except KeyboardInterrupt:
            self.print("\nInterrupted: disarming both boards.")
        except Exception as exc:  # noqa: BLE001
            self.print(f"\nSession error: {exc}")
            self.marker("error", message=str(exc))
        finally:
            self.disarm_all()
            self.write_meta(ended_utc=utc_iso(self.clock()), status=status, segments_completed=self.completed,
                            parse_errors={r: l.parse_errors for r, l in self.links.items()},
                            ft_rows={r: l.ft_rows for r, l in self.links.items()})
        return status
