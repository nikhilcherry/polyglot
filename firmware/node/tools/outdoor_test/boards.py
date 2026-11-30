"""Finding and verifying the two DriveLink boards (preflight). Nothing in this module
transmits RF: it only reads firmware identity (/info, /stats) over USB serial.

Design rules (from the field-test brief):
  * never assume a COM port number; never pick a port arbitrarily
  * boards are identified by the node ID they report, not by port
  * every wait is bounded; a missing board is reported by name and the result is WAITING
  * the expected radio settings are READ from the firmware source (radio_config.h), so there
    is one source of truth, and are also compared with the indoor baseline report
"""
from __future__ import annotations

import json
import re
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Dict, List, Optional

import ftlog

REPO = Path(__file__).resolve().parents[2]
RADIO_CONFIG_H = REPO / "include" / "config" / "radio_config.h"
NODE_ROLES_H = REPO / "include" / "config" / "node_roles.h"
CODEC_H = REPO / "src" / "protocol" / "codec.h"
VERSION_H = REPO / "include" / "drivelink_version.h"
BASELINE_JSON = Path(__file__).resolve().parent / "baseline_indoor.json"

# USB vendor IDs of the bridges used on ESP32-S3 boards (Heltec V3 uses a CP2102).
KNOWN_VIDS = {0x303A: "Espressif", 0x10C4: "Silicon Labs CP210x", 0x1A86: "WCH CH34x", 0x0403: "FTDI"}


# ---- expected configuration, read from source ------------------------------------------

def _const(text: str, name: str):
    m = re.search(r"constexpr\s+[\w:<>]+\s+%s\s*=\s*([^;]+);" % re.escape(name), text)
    if not m:
        raise ValueError(f"{name} not found")
    raw = m.group(1).strip()
    raw = re.sub(r"(?<=\d)f$", "", raw)
    if raw in ("true", "false"):
        return raw == "true"
    if raw.lower().startswith("0x"):
        return int(raw, 16)
    try:
        return int(raw)
    except ValueError:
        return float(raw)


def read_expected_config(radio_h: Path = RADIO_CONFIG_H, codec_h: Path = CODEC_H) -> dict:
    t = radio_h.read_text(encoding="utf-8", errors="replace")
    c = codec_h.read_text(encoding="utf-8", errors="replace")
    payload = _const(c, "MAX_PAYLOAD")
    overhead = _const(c, "HEADER_SIZE") + _const(c, "CRC_SIZE")
    return {
        "freq_mhz": float(_const(t, "FREQUENCY_MHZ")),
        "bw_khz": float(_const(t, "BANDWIDTH_KHZ")),
        "sf": _const(t, "SPREADING_FACTOR"),
        "cr": _const(t, "CODING_RATE_DENOM"),
        "preamble": _const(t, "PREAMBLE_SYMBOLS"),
        "crc": int(_const(t, "LORA_CRC_ON")),
        "sync": _const(t, "SYNC_WORD"),
        "tx_min": _const(t, "TX_POWER_MIN_DBM"),
        "tx_max": _const(t, "TX_POWER_MAX_DBM"),
        "tx_init": _const(t, "TX_POWER_INITIAL_DBM"),
        "tx_ceiling": _const(t, "PROTOTYPE_TX_POWER_CEILING_DBM"),
        "approved": int(_const(t, "SETTINGS_APPROVED")),
        "tx_enabled": int(_const(t, "RF_TX_ENABLED")),
        "duty_enf_permille": _const(t, "DUTY_CYCLE_ENFORCED_PERMILLE"),
        "duty_reg_permille": _const(t, "DUTY_CYCLE_REGULATORY_PERMILLE"),
        "window_ms": _const(t, "DUTY_CYCLE_WINDOW_MS"),
        "ping_ms": _const(t, "PING_INTERVAL_MS"),
        "jitter_ms": _const(t, "PING_JITTER_MS"),
        "band_min_mhz": float(_const(t, "BAND_MIN_MHZ")),
        "band_max_mhz": float(_const(t, "BAND_MAX_MHZ")),
        "max_bw_khz": float(_const(t, "MAX_BANDWIDTH_KHZ")),
        "max_packet": payload + overhead,
    }


def read_known_nodes(path: Path = NODE_ROLES_H) -> Dict[str, str]:
    t = path.read_text(encoding="utf-8", errors="replace")
    return {m.group(1).upper(): m.group(2) for m in re.finditer(r"\{0x([0-9A-Fa-f]{8}),\s*'(\w)'\}", t)}


def read_fw_version(path: Path = VERSION_H) -> str:
    m = re.search(r'DRIVELINK_VERSION\s*=\s*"([^"]+)"', path.read_text(encoding="utf-8", errors="replace"))
    if not m:
        raise ValueError("DRIVELINK_VERSION not found")
    return m.group(1)


def load_baseline(path: Path = BASELINE_JSON) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


# ---- checks ------------------------------------------------------------------------------

@dataclass
class Check:
    name: str
    ok: bool
    detail: str = ""
    blocking: bool = True  # a failed non-blocking check is a warning


def _close(a, b, tol=1e-3) -> bool:
    try:
        return abs(float(a) - float(b)) <= tol
    except (TypeError, ValueError):
        return False


RADIO_KEYS = ("freq_mhz", "bw_khz", "sf", "cr", "preamble", "crc", "tx_min", "tx_max", "max_packet")


def check_source_vs_baseline(expected: dict, baseline: dict) -> List[Check]:
    """The firmware SOURCE must still match the indoor report the field test is compared with."""
    out = []
    for k in RADIO_KEYS:
        want = baseline["radio"].get(k)
        have = expected.get(k)
        out.append(Check(f"source {k} = indoor baseline", _close(want, have),
                         f"source {have}, indoor report {want}", blocking=False))
    return out


def check_board_config(fi: dict, expected: dict) -> List[Check]:
    """What the board REPORTS must match the source and the safeguards must be intact."""
    out: List[Check] = []

    def eq(key, label=None, tol=1e-3):
        have = ftlog.to_float(fi.get(key))
        want = expected[key]
        out.append(Check(f"{label or key}", have is not None and _close(have, want, tol),
                         f"board {fi.get(key)}, source {want}"))

    for k in ("freq_mhz", "bw_khz", "sf", "cr", "preamble", "crc", "tx_min", "tx_max", "tx_init",
              "duty_enf_permille", "duty_reg_permille", "window_ms", "max_packet"):
        eq(k)
    sync = ftlog.to_int(fi.get("sync"))
    out.append(Check("sync word", sync == expected["sync"], f"board {fi.get('sync')}, source {expected['sync']:#04x}"))

    tx_max = ftlog.to_float(fi.get("tx_max"))
    ceiling = ftlog.to_float(fi.get("tx_ceiling"))
    out.append(Check("TX power ceiling respected", tx_max is not None and ceiling is not None and tx_max <= ceiling,
                     f"tx_max {fi.get('tx_max')} dBm, ceiling {fi.get('tx_ceiling')} dBm"))
    f, bw = ftlog.to_float(fi.get("freq_mhz")), ftlog.to_float(fi.get("bw_khz"))
    in_band = (f is not None and bw is not None and f - bw / 2000 >= expected["band_min_mhz"]
               and f + bw / 2000 <= expected["band_max_mhz"] and bw <= expected["max_bw_khz"])
    out.append(Check("channel inside 865-868 MHz, BW <= 200 kHz", in_band, f"{fi.get('freq_mhz')} MHz, {fi.get('bw_khz')} kHz"))
    enf, reg = ftlog.to_int(fi.get("duty_enf_permille")), ftlog.to_int(fi.get("duty_reg_permille"))
    out.append(Check("2% firmware airtime cap intact", enf == 20 and reg is not None and enf <= reg,
                     f"enforced {enf} permille, regulatory figure {reg} permille"))
    out.append(Check("settings approved flag", fi.get("approved") == "1", f"approved={fi.get('approved')}"))
    out.append(Check("RF TX enabled in firmware (needed to test)", fi.get("tx_enabled") == "1", f"tx_enabled={fi.get('tx_enabled')}"))
    out.append(Check("radio initialised", fi.get("radio") == "1", f"radio={fi.get('radio')}"))
    out.append(Check("OLED present", fi.get("oled") == "1", f"oled={fi.get('oled')}", blocking=False))
    out.append(Check("board boots DISARMED (silent)", fi.get("armed") == "0", f"armed={fi.get('armed')}"))
    return out


# ---- serial discovery & probing ------------------------------------------------------------

@dataclass
class PortInfo:
    device: str
    description: str = ""
    vid: Optional[int] = None
    pid: Optional[int] = None
    serial_number: Optional[str] = None


def list_candidate_ports(all_ports: bool = False, comports: Optional[Callable] = None) -> List[PortInfo]:
    """USB serial ports that could be a DriveLink board. Bluetooth/virtual ports are skipped:
    opening them can hang. Pass all_ports=True to include every USB serial port."""
    if comports is None:
        from serial.tools import list_ports
        comports = list_ports.comports
    out = []
    for p in comports():
        desc = getattr(p, "description", "") or ""
        vid = getattr(p, "vid", None)
        if "bluetooth" in desc.lower() or vid is None:
            continue
        if not all_ports and vid not in KNOWN_VIDS:
            continue
        out.append(PortInfo(p.device, desc, vid, getattr(p, "pid", None), getattr(p, "serial_number", None)))
    return sorted(out, key=lambda x: x.device)


@dataclass
class ProbeResult:
    port: str
    status: str                      # field | legacy | silent | error
    fi: Optional[dict] = None
    role_from_stats: Optional[str] = None
    detail: str = ""

    @property
    def node(self) -> Optional[str]:
        return self.fi.get("node").upper() if self.fi and self.fi.get("node") else None


def open_serial(port: str, baud: int = 115200, timeout: float = 0.1):
    """Opens WITHOUT toggling DTR/RTS, so the ESP32 is not reset by the open."""
    import serial
    s = serial.Serial()
    s.port = port
    s.baudrate = baud
    s.timeout = timeout
    s.dtr = False
    s.rts = False
    s.open()
    return s


def probe_port(port: str, open_fn: Optional[Callable] = None, timeout_s: float = 3.0,
               clock: Callable[[], float] = time.monotonic) -> ProbeResult:
    """Asks one port for /info and /stats and decides what is on the other end. Neither
    command transmits."""
    open_fn = open_fn or open_serial
    try:
        ser = open_fn(port)
    except Exception as exc:  # noqa: BLE001 - report any OS/serial error as text
        return ProbeResult(port, "error", detail=f"cannot open: {exc}")
    fi = None
    role = None
    buf = b""
    try:
        try:
            ser.reset_input_buffer()
        except Exception:  # noqa: BLE001
            pass
        ser.write(b"\n/info\n/stats\n")
        deadline = clock() + timeout_s
        while clock() < deadline and fi is None:
            chunk = ser.read(512)
            if not chunk:
                continue
            buf += chunk
            *lines, buf = buf.split(b"\n")
            for raw in lines:
                text = raw.decode(errors="replace").strip()
                parsed = ftlog.parse_fi(text)
                if parsed is not None:
                    fi = parsed
                m = re.search(r"STATS node (\w)", text)
                if m:
                    role = m.group(1)
    finally:
        try:
            ser.close()
        except Exception:  # noqa: BLE001
            pass
    if fi is not None:
        return ProbeResult(port, "field", fi=fi, role_from_stats=role)
    if role is not None:
        return ProbeResult(port, "legacy", role_from_stats=role,
                           detail="DriveLink firmware WITHOUT field mode: it transmits on its own, "
                                  "so it cannot be held silent. Flash the `field` build (deliberate step).")
    return ProbeResult(port, "silent", detail="no DriveLink reply within the timeout (not a DriveLink board, "
                                              "wrong baud, or busy in another program)")


# ---- the preflight ---------------------------------------------------------------------------

@dataclass
class BoardFinding:
    role: str
    node: str
    port: str
    fi: dict
    checks: List[Check] = field(default_factory=list)


@dataclass
class Preflight:
    state: str = "WAITING"           # READY | WAITING | BLOCKED
    ports: List[PortInfo] = field(default_factory=list)
    probes: List[ProbeResult] = field(default_factory=list)
    boards: Dict[str, BoardFinding] = field(default_factory=dict)   # role -> finding
    missing: List[str] = field(default_factory=list)
    problems: List[str] = field(default_factory=list)
    warnings: List[str] = field(default_factory=list)
    global_checks: List[Check] = field(default_factory=list)

    @property
    def ready(self) -> bool:
        return self.state == "READY"


def run_preflight(ports: Optional[List[str]] = None, all_ports: bool = False, open_fn: Optional[Callable] = None,
                  comports: Optional[Callable] = None, probe_timeout_s: float = 3.0,
                  expected: Optional[dict] = None, known: Optional[Dict[str, str]] = None,
                  baseline: Optional[dict] = None, fw_version: Optional[str] = None,
                  clock: Callable[[], float] = time.monotonic) -> Preflight:
    expected = expected or read_expected_config()
    known = known or read_known_nodes()
    baseline = baseline or load_baseline()
    fw_version = fw_version or read_fw_version()
    pf = Preflight()

    pf.global_checks = check_source_vs_baseline(expected, baseline)

    if ports:
        pf.ports = [PortInfo(p) for p in ports]
    else:
        pf.ports = list_candidate_ports(all_ports=all_ports, comports=comports)

    for p in pf.ports:
        pf.probes.append(probe_port(p.device, open_fn, probe_timeout_s, clock))

    for pr in pf.probes:
        if pr.status == "legacy":
            pf.problems.append(f"{pr.port}: {pr.detail}")
        elif pr.status == "error":
            pf.warnings.append(f"{pr.port}: {pr.detail}")
        elif pr.status == "silent":
            pf.warnings.append(f"{pr.port}: {pr.detail}")

    seen: Dict[str, str] = {}
    for pr in pf.probes:
        if pr.status != "field":
            continue
        node = pr.node
        if node is None or node not in known:
            pf.problems.append(f"{pr.port}: board reports node '{pr.fi.get('node')}', which is not in node_roles.h")
            continue
        if node in seen:
            pf.problems.append(f"node {node} answers on both {seen[node]} and {pr.port}")
            continue
        seen[node] = pr.port
        role = known[node]
        finding = BoardFinding(role, node, pr.port, pr.fi)
        finding.checks = check_board_config(pr.fi, expected)
        finding.checks.append(Check("firmware version", pr.fi.get("fw") == fw_version,
                                    f"board {pr.fi.get('fw')}, source {fw_version}"))
        finding.checks.append(Check("field-test firmware", bool(pr.fi.get("field")), f"field={pr.fi.get('field')}"))
        finding.checks.append(Check("role matches node_roles.h", pr.fi.get("role") == role,
                                    f"board role {pr.fi.get('role')}, table {role}"))
        pf.boards[role] = finding

    for node, role in sorted(known.items(), key=lambda kv: kv[1]):
        if role not in pf.boards:
            pf.missing.append(f"node {role} ({node})")

    for f in pf.boards.values():
        for c in f.checks:
            if not c.ok:
                (pf.problems if c.blocking else pf.warnings).append(f"node {f.role} {f.node} on {f.port}: {c.name} ({c.detail})")
    for c in pf.global_checks:
        if not c.ok:
            pf.warnings.append(f"{c.name} ({c.detail})")

    if pf.problems:
        pf.state = "BLOCKED"
    elif pf.missing:
        pf.state = "WAITING"
    else:
        pf.state = "READY"
    return pf


def format_preflight(pf: Preflight) -> str:
    L = ["", "=" * 72, " DriveLink outdoor test - PREFLIGHT   (no RF has been transmitted)", "=" * 72]
    if pf.ports:
        L.append("USB serial ports examined:")
        for p in pf.ports:
            vend = KNOWN_VIDS.get(p.vid, "") if p.vid else ""
            L.append(f"  {p.device:8s} {p.description} {vend}")
    else:
        L.append("USB serial ports examined: none found")
    for pr in pf.probes:
        L.append(f"  probe {pr.port}: {pr.status}" + (f" node={pr.node}" if pr.node else "") + (f" - {pr.detail}" if pr.detail else ""))
    L.append("")
    for role in sorted(pf.boards):
        f = pf.boards[role]
        fi = f.fi
        L.append(f"Node {role}  {f.node}  on {f.port}   fw {fi.get('fw')}  proto {fi.get('proto')}  build {fi.get('field')}  armed={fi.get('armed')}")
        L.append(f"   radio {fi.get('freq_mhz')} MHz  BW {fi.get('bw_khz')} kHz  SF{fi.get('sf')}  CR 4/{fi.get('cr')}  preamble {fi.get('preamble')}  CRC {fi.get('crc')}")
        L.append(f"   TX power (conducted) {fi.get('tx_min')}..{fi.get('tx_max')} dBm  duty cap {fi.get('duty_enf_permille')} permille  max packet {fi.get('max_packet')} B")
        bad = [c for c in f.checks if not c.ok]
        L.append(f"   checks: {len(f.checks) - len(bad)}/{len(f.checks)} passed")
        for c in bad:
            L.append(f"   {'FAIL' if c.blocking else 'warn'}: {c.name} - {c.detail}")
    for m in pf.missing:
        L.append(f"MISSING: {m} - not found")
    for p in pf.problems:
        L.append(f"PROBLEM: {p}")
    for w in pf.warnings:
        L.append(f"warning: {w}")
    L.append("")
    msg = {
        "READY": "READY: both boards found, silent (disarmed) and verified.",
        "WAITING": "WAITING: connect the missing board(s) and run the same command again.",
        "BLOCKED": "BLOCKED: fix the problems above. Nothing was transmitted.",
    }[pf.state]
    L.append(msg)
    L.append("Software preparation only; no hardware validation is claimed until a real run completes.")
    L.append("=" * 72)
    return "\n".join(L)
