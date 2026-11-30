"""Parsers for the field-test serial lines (FH / FT / FS / FI / FC).

The formats are defined by the firmware (src/field/field_format.h). An EMPTY field means
"not measured": it is parsed as None and never as 0.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Optional

FT_COLUMNS = ("board_ms,node,peer,kind,type,seq,dir,rssi_dbm,snr_db,tx_dbm,"
              "air_meas_us,air_calc_us,lat_ms,status").split(",")


@dataclass
class FtRow:
    board_ms: int
    node: str
    peer: Optional[str]
    kind: str            # PKT | LINK | STATE
    type: Optional[str]  # PING | PONG | TEXT | ACK | None
    seq: Optional[int]
    dir: Optional[str]   # TX | RX | None
    rssi_dbm: Optional[float]
    snr_db: Optional[float]
    tx_dbm: Optional[int]
    air_meas_us: Optional[int]
    air_calc_us: Optional[int]
    lat_ms: Optional[int]
    status: str


def _opt(s: str, conv):
    s = s.strip()
    if s == "":
        return None
    return conv(s)


def parse_ft(line: str) -> Optional[FtRow]:
    """Returns None for anything that is not a well-formed FT row (never raises)."""
    if not line.startswith("FT,"):
        return None
    parts = line.rstrip("\r\n").split(",")
    if len(parts) != len(FT_COLUMNS) + 1:
        return None
    try:
        return FtRow(
            board_ms=int(parts[1]),
            node=parts[2].strip().upper(),
            peer=_opt(parts[3], str.upper),
            kind=parts[4],
            type=_opt(parts[5], str),
            seq=_opt(parts[6], int),
            dir=_opt(parts[7], str),
            rssi_dbm=_opt(parts[8], float),
            snr_db=_opt(parts[9], float),
            tx_dbm=_opt(parts[10], int),
            air_meas_us=_opt(parts[11], int),
            air_calc_us=_opt(parts[12], int),
            lat_ms=_opt(parts[13], int),
            status=parts[14].strip(),
        )
    except ValueError:
        return None


def parse_kv(line: str, tag: str) -> Optional[dict]:
    """Parses 'TAG k=v k=v ...'. Empty values become None. Returns None if the tag is wrong."""
    if not line.startswith(tag + " "):
        return None
    out: dict = {}
    for tok in line[len(tag) + 1:].split():
        if "=" not in tok:
            return None
        k, v = tok.split("=", 1)
        out[k] = None if v == "" else v
    return out


def parse_fi(line: str) -> Optional[dict]:
    return parse_kv(line, "FI")


def parse_fs(line: str) -> Optional[dict]:
    return parse_kv(line, "FS")


def parse_fc(line: str) -> Optional[dict]:
    return parse_kv(line, "FC")


def to_float(v) -> Optional[float]:
    try:
        return None if v is None else float(v)
    except (TypeError, ValueError):
        return None


def to_int(v) -> Optional[int]:
    try:
        if v is None:
            return None
        return int(str(v), 0)
    except (TypeError, ValueError):
        return None
