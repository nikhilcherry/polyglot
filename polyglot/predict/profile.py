"""Version 1 pulse-distance profiles: validation, learning and framing.

Everything here uses integers only. ``frame`` is the reference for the C++
framer, so it contains no learning or recovery heuristics: a capture either has
exactly the declared shape or it is unsupported.
"""

PROFILE_VERSION = 1
MAX_TIMINGS = 1023
MAX_PARTS = 8
MAX_BITS = 512
CAPTURE_IDLE_US = 50_000
U32_MAX = 0xFFFFFFFF

# Window half-width in thousandths of the cluster median (the contract's 25%).
MAX_TOLERANCE = 250
# One-space medians above this multiple of the zero-space are more likely to be
# gaps than data. This is a limit on the supported subset, not a timing guess.
MAX_ONE_TO_ZERO = 6

_PROFILE_KEYS = {"version", "mark", "zero", "one", "gap", "parts"}
_PART_KEYS = {"bits", "header", "stop"}
_RAW_KEYS = {
    "ev", "experiment", "boot", "seq", "timings", "overflow",
    "start_ms", "end_ms", "capture_loss",
}


def is_int(value):
    return type(value) is int


def _window(value, name):
    if type(value) not in (list, tuple) or len(value) != 2:
        raise ValueError(f"{name}: expected [lo, hi]")
    lo, hi = value
    if not is_int(lo) or not is_int(hi) or not 1 <= lo <= hi <= U32_MAX:
        raise ValueError(f"{name}: bounds must be positive ordered uint32 integers")
    return lo, hi


def raw_length(profile):
    """Number of durations in a complete frame of this (validated) profile."""
    total = len(profile["parts"]) - 1  # separators
    for part in profile["parts"]:
        total += 2 * part["bits"] + (2 if part["header"] is not None else 0)
        total += 1 if part["stop"] else 0
    return total


def validate_profile(profile):
    """Raise ValueError unless ``profile`` is a valid version 1 profile.

    A window's center is (lo + hi) / 2. All ratios are integer cross-products.
    """
    if type(profile) is not dict or set(profile) != _PROFILE_KEYS:
        raise ValueError("profile: missing or extra fields")
    if not is_int(profile["version"]) or profile["version"] != PROFILE_VERSION:
        raise ValueError("profile: unsupported version")
    _window(profile["mark"], "mark")
    zero = _window(profile["zero"], "zero")
    one = _window(profile["one"], "one")
    gap = _window(profile["gap"], "gap")
    if 8 * (one[0] - zero[1]) < sum(zero):
        raise ValueError("profile: the band between zero and one is too narrow")
    if 2 * sum(one) < 3 * sum(zero):
        raise ValueError("profile: zero and one spaces are too similar")
    if one[1] >= gap[0]:
        raise ValueError("profile: the one window reaches the gap window")
    if gap[1] >= CAPTURE_IDLE_US:
        raise ValueError("profile: the gap window reaches the capture idle time")

    parts = profile["parts"]
    if type(parts) is not list or not 1 <= len(parts) <= MAX_PARTS:
        raise ValueError("profile: expected 1 to 8 parts")
    bits = 0
    for number, part in enumerate(parts):
        if type(part) is not dict or set(part) != _PART_KEYS:
            raise ValueError("part: missing or extra fields")
        if not is_int(part["bits"]) or not 1 <= part["bits"] <= MAX_BITS:
            raise ValueError("part: invalid bit count")
        bits += part["bits"]
        if type(part["stop"]) is not bool:
            raise ValueError("part: stop must be true or false")
        if not part["stop"] and number != len(parts) - 1:
            raise ValueError("part: a stop mark is required before a gap")
        header = part["header"]
        if header is not None:
            if type(header) not in (list, tuple) or len(header) != 2:
                raise ValueError("part: header must be null or two windows")
            _window(header[0], "header mark")
            _window(header[1], "header space")
    if bits > MAX_BITS:
        raise ValueError("profile: more than 512 data bits")
    if raw_length(profile) > MAX_TIMINGS:
        raise ValueError("profile: a frame needs more than 1023 timings")


def raw_timings(raw):
    """Validate one raw event object and return its timings list."""
    if type(raw) is not dict or not set(raw) <= _RAW_KEYS:
        raise ValueError("raw: expected a raw event without extra fields")
    if "timings" not in raw or "overflow" not in raw:
        raise ValueError("raw: timings and overflow are required")
    if raw.get("ev", "raw") != "raw":
        raise ValueError("raw: not a raw event")
    if type(raw["overflow"]) is not bool or type(raw.get("capture_loss", False)) is not bool:
        raise ValueError("raw: overflow and capture_loss must be true or false")
    if raw["overflow"]:
        raise ValueError("raw: the capture overflowed")
    if raw.get("capture_loss", False):
        raise ValueError("raw: capture loss was reported")
    timings = raw["timings"]
    if type(timings) is not list or not 1 <= len(timings) <= MAX_TIMINGS:
        raise ValueError("raw: expected 1 to 1023 timings")
    if not all(is_int(x) and 1 <= x <= U32_MAX for x in timings):
        raise ValueError("raw: timings must be positive uint32 integers")
    return timings


def _frame_timings(timings, profile):
    if len(timings) != raw_length(profile):
        raise ValueError("frame: wrong number of timings")
    mark, zero, one, gap = (profile[k] for k in ("mark", "zero", "one", "gap"))
    stream = iter(timings)

    def expect(window, what):
        value = next(stream)
        if not window[0] <= value <= window[1]:
            raise ValueError(f"frame: {what} is outside its window")

    frame_parts = []
    for number, part in enumerate(profile["parts"]):
        if number:
            expect(gap, "gap")
        if part["header"] is not None:
            expect(part["header"][0], "header mark")
            expect(part["header"][1], "header space")
        bits = []
        for _ in range(part["bits"]):
            expect(mark, "data mark")
            space = next(stream)
            if zero[0] <= space <= zero[1]:
                bits.append("0")
            elif one[0] <= space <= one[1]:
                bits.append("1")
            else:
                raise ValueError("frame: data space is uncertain")
        if part["stop"]:
            expect(mark, "stop mark")
        frame_parts.append("".join(bits))
    return frame_parts


def frame(raw, profile):
    """Return one nonempty bit string per part, or raise ValueError.

    Trailing idle must already have been removed. Nothing is skipped, repaired
    or rounded to the nearer threshold.
    """
    validate_profile(profile)
    return _frame_timings(raw_timings(raw), profile)


def _median(values):
    return sorted(values)[(len(values) - 1) // 2]


def _cluster(values, name, tolerance=MAX_TOLERANCE):
    """Median window for one cluster; refuse any sample outside the tolerance."""
    middle = _median(values)
    for value in values:
        if 1000 * abs(value - middle) > tolerance * middle:
            raise ValueError(f"{name} timings vary too much")
    lo = (middle * (1000 - tolerance) + 999) // 1000
    hi = middle * (1000 + tolerance) // 1000
    return [lo, hi]


def _split_spaces(values):
    """Split sorted spaces wherever the next value is over 20% longer."""
    groups = []
    for value in sorted(values):
        if groups and 5 * (value - groups[-1][-1]) <= groups[-1][-1]:
            groups[-1].append(value)
        else:
            groups.append([value])
    return groups


def _walk(timings, mark, one_max):
    """Split one capture into (header, bit count) parts plus the gaps between."""
    parts, gaps, header, bits = [], [], None, 0
    for i in range(0, len(timings) - 1, 2):
        pulse, space = timings[i], timings[i + 1]
        if not mark[0] <= pulse <= mark[1]:
            if 2 * pulse < mark[0] + mark[1] or bits or header is not None:
                raise ValueError("unexpected mark length inside a part")
            header = (pulse, space)
        elif space <= one_max:
            bits += 1
        else:
            if not bits:
                raise ValueError("a part has no data bits")
            parts.append((header, bits))
            gaps.append(space)
            header, bits = None, 0
    if not bits:
        raise ValueError("the last part has no data bits")
    if not mark[0] <= timings[-1] <= mark[1]:
        raise ValueError("the stop mark is not a data mark")
    parts.append((header, bits))
    return parts, gaps


def make_profile(captures):
    """Learn a version 1 profile from a flat list of training captures.

    Raises ValueError for anything that is not clean, fixed-shape
    pulse-distance data. Every part, including the last, must have a stop mark.
    """
    if type(captures) not in (list, tuple) or not captures:
        raise ValueError("at least one training capture is required")
    signals = [raw_timings(raw) for raw in captures]
    if any(len(t) % 2 == 0 for t in signals):
        raise ValueError("a capture must end with a stop mark, without trailing idle")
    if len({len(t) for t in signals}) != 1:
        raise ValueError("captures have different lengths")
    if len(signals[0]) < 3:
        raise ValueError("captures are too short")

    middle_mark = _median([x for t in signals for x in t[0::2]])

    def is_header(pulse):
        return 4 * abs(pulse - middle_mark) > middle_mark and 2 * pulse >= 3 * middle_mark

    data_marks = [x for t in signals for x in t[0::2] if not is_header(x)]
    mark = _cluster(data_marks, "mark")

    def data_spaces(timings):
        return [timings[i + 1] for i in range(0, len(timings) - 1, 2)
                if not is_header(timings[i])]

    groups = _split_spaces([x for t in signals for x in data_spaces(t)])
    if len(groups) < 2:
        raise ValueError("zero and one spaces cannot be separated")
    zeros, ones = groups[0], groups[1]
    zero_mid, one_mid = _median(zeros), _median(ones)
    if 2 * one_mid < 3 * zero_mid:
        raise ValueError("zero and one spaces are too similar")
    if one_mid > MAX_ONE_TO_ZERO * zero_mid:
        raise ValueError("zero and one spaces cannot be separated from gaps")
    for timings in signals:
        spaces = data_spaces(timings)
        if not any(x <= zeros[-1] for x in spaces) or not any(
                ones[0] <= x <= ones[-1] for x in spaces):
            raise ValueError("every capture must contain both bit values")

    # Use the widest tolerance, up to 25%, that leaves the required guard band.
    tolerance = min(
        MAX_TOLERANCE,
        (1000 * one_mid - 1250 * zero_mid) // (one_mid + zero_mid),
    )
    zero = _cluster(zeros, "zero-space", tolerance)
    one = _cluster(ones, "one-space", tolerance)

    walks = [_walk(t, mark, ones[-1]) for t in signals]
    shapes = {tuple((h is not None, n) for h, n in parts) for parts, _ in walks}
    if len(shapes) != 1:
        raise ValueError("captures have different parts")
    shape = shapes.pop()
    if len(shape) > MAX_PARTS:
        raise ValueError("captures have more than 8 parts")

    if len(shape) == 1:
        # No gap can occur, so declare a canonical range that cannot be data.
        gap = [2 * one[1], CAPTURE_IDLE_US - 1]
    else:
        windows = []
        for index in range(len(shape) - 1):
            observed = [gaps[index] for _, gaps in walks]
            if max(observed) >= CAPTURE_IDLE_US:
                raise ValueError("a gap reaches the capture idle time")
            windows.append(_cluster(observed, "gap"))
        gap = [min(w[0] for w in windows),
               min(max(w[1] for w in windows), CAPTURE_IDLE_US - 1)]

    parts = []
    for index, (has_header, bits) in enumerate(shape):
        header = None
        if has_header:
            found = [walk[0][index][0] for walk in walks]
            header = [_cluster([h[0] for h in found], "header mark"),
                      _cluster([h[1] for h in found], "header space")]
        parts.append({"bits": bits, "header": header, "stop": True})

    profile = {"version": PROFILE_VERSION, "mark": mark, "zero": zero,
               "one": one, "gap": gap, "parts": parts}
    validate_profile(profile)
    for timings in signals:
        _frame_timings(timings, profile)
    return profile
