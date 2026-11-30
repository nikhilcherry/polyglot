"""Strict encoder and decoder for the version 1 temperature matcher payload."""
import struct

from .profile import PROFILE_VERSION, is_int, validate_profile

MAGIC = b"PGM"
MAX_ROWS = 16
MAX_PAYLOAD = 1246


def encode_matcher(profile, rows):
    """Encode ``rows``, a list of (temperature, parts) pairs, as PGM bytes."""
    validate_profile(profile)
    if type(rows) not in (list, tuple) or not 1 <= len(rows) <= MAX_ROWS:
        raise ValueError("matcher: expected 1 to 16 rows")
    counts = [part["bits"] for part in profile["parts"]]
    out = bytearray(MAGIC)
    out += bytes([PROFILE_VERSION, len(counts)])
    for key in ("mark", "zero", "one", "gap"):
        out += struct.pack(">II", *profile[key])
    for part in profile["parts"]:
        header = part["header"]
        flags = (header is not None) | part["stop"] << 1
        bounds = [0, 0, 0, 0] if header is None else [*header[0], *header[1]]
        out += struct.pack(">HB4I", part["bits"], flags, *bounds)
    out.append(len(rows))

    previous, seen = None, set()
    size = (sum(counts) + 7) // 8
    for row in rows:
        if type(row) not in (list, tuple) or len(row) != 2:
            raise ValueError("matcher: a row is a temperature and its parts")
        temperature, parts = row
        if not is_int(temperature) or not -32768 <= temperature <= 32767:
            raise ValueError("matcher: temperature must be a signed 16-bit integer")
        if previous is not None and temperature <= previous:
            raise ValueError("matcher: temperatures must be strictly ascending")
        previous = temperature
        if type(parts) not in (list, tuple) or any(
                type(p) is not str or set(p) - {"0", "1"} for p in parts):
            raise ValueError("matcher: parts must be strings of 0 and 1")
        if [len(p) for p in parts] != counts:
            raise ValueError("matcher: a row does not have the profile's parts")
        bits = "".join(parts)
        if bits in seen:
            raise ValueError("matcher: two temperatures have the same signal")
        seen.add(bits)
        out += struct.pack(">h", temperature)
        out += int(bits.ljust(size * 8, "0"), 2).to_bytes(size, "big")
    if len(out) > MAX_PAYLOAD:
        raise ValueError("matcher: payload is too large")
    return bytes(out)


def decode_matcher(payload):
    """Return (profile, rows), or raise ValueError for any noncanonical payload."""
    if type(payload) is not bytes or not 1 <= len(payload) <= MAX_PAYLOAD:
        raise ValueError("matcher: invalid payload length")
    position = 0

    def take(fmt):
        nonlocal position
        size = struct.calcsize(fmt)
        if position + size > len(payload):
            raise ValueError("matcher: truncated payload")
        values = struct.unpack_from(fmt, payload, position)
        position += size
        return values

    magic, version, part_count = take(">3sBB")
    if magic != MAGIC or version != PROFILE_VERSION:
        raise ValueError("matcher: unsupported format or version")
    profile = {"version": version}
    for key in ("mark", "zero", "one", "gap"):
        profile[key] = list(take(">II"))
    profile["parts"] = []
    for _ in range(part_count):
        bits, flags, a, b, c, d = take(">HB4I")
        if flags & ~3:
            raise ValueError("matcher: unknown part flags")
        if not flags & 1 and (a or b or c or d):
            raise ValueError("matcher: header bounds without a header")
        profile["parts"].append({
            "bits": bits,
            "header": [[a, b], [c, d]] if flags & 1 else None,
            "stop": bool(flags & 2),
        })
    validate_profile(profile)

    (row_count,) = take(">B")
    if not 1 <= row_count <= MAX_ROWS:
        raise ValueError("matcher: expected 1 to 16 rows")
    total = sum(part["bits"] for part in profile["parts"])
    size = (total + 7) // 8
    rows = []
    for _ in range(row_count):
        (temperature,) = take(">h")
        (packed,) = take(f">{size}s")
        bits = format(int.from_bytes(packed, "big"), f"0{size * 8}b")
        parts, start = [], 0
        for part in profile["parts"]:
            parts.append(bits[start:start + part["bits"]])
            start += part["bits"]
        rows.append((temperature, parts))
    if position != len(payload):
        raise ValueError("matcher: extra bytes after the last row")
    # Covers padding, ordering and duplicate signals with one set of rules.
    if encode_matcher(profile, rows) != payload:
        raise ValueError("matcher: noncanonical payload")
    return profile, rows
