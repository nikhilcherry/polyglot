"""Exhaustive, abstaining solver for one changing whole-number temperature.

Supported explanations
----------------------
A model is one number field plus derived blocks. Together they must explain
every bit that changed in training. Other bits stay constant.

* Number field: 4-8 contiguous bits in one part, LSB or MSB first, with value
  k*T+c, where k is -2, -1, 1 or 2. No wrapping. Bits that cannot change between
  the lowest and highest taught temperatures are trimmed, because including them
  describes the same function.
* Derived blocks: 4 or 8 bits, aligned within their part, that don't overlap the
  number field:
    - a copy or inverted copy of any 4 or 8 contiguous bits in one part; or
    - a sum, negated sum (this covers inverted sums) or XOR of a contiguous run
      of aligned 4- or 8-bit units, entirely before or after the block, plus a
      constant. The run may cross parts. Units and result use the same bit order.
* A copied block must have changed in training. At least one checksum input
  must change in training. The checksum output may stay constant there.
* Dependencies must lead back to the number field without a cycle.

Why this covers every combination without listing them all
---------------------------------------------------------
Build one candidate frame X, then test every component that can be part of a
complete model. If they all hold on X, and every model that leaves a bit constant
agrees with X there, following any model's dependencies in order must give X.
Require a witness with disjoint outputs and acyclic dependencies before making
a prediction. The consensus check uses a conservative superset of eligible
components. Any disagreement in that superset results in abstention.
"""
import re
import time

from .digest import digest
from .matcher import MAX_ROWS, encode_matcher
from .profile import _frame_timings, is_int, make_profile, raw_timings

SOLVER_VERSION = 1
MAX_SEARCH_STEPS = 5_000_000
MAX_WALL_SECONDS = 20
MAX_COMPONENTS = 32_768
MIN_TAUGHT = 3
MIN_SILENCE_MS = 700
MAX_TEMPERATURES = 64


class _Abstain(Exception):
    pass


class _Budget:
    """Bounds both work and wall time. Running out always means abstaining."""

    def __init__(self, steps, seconds):
        self.steps = steps
        self.deadline = time.monotonic() + seconds
        self.next_clock = 0
        self.used = 0
        self.components = 0

    def spend(self, amount=1):
        self.used += amount
        if self.used > self.steps:
            raise _Abstain("The search limit was reached before every explanation was checked.")
        if self.used >= self.next_clock:
            self.next_clock = self.used + 1000
            self.check_time()

    def check_time(self):
        if time.monotonic() > self.deadline:
            raise _Abstain("The time limit was reached before every explanation was checked.")

    def add_component(self):
        self.components += 1
        if self.components > MAX_COMPONENTS:
            raise _Abstain("The component limit was reached before every explanation was checked.")


# --- Training evidence -----------------------------------------------------

def _check_independent(events):
    """Refuse reused events and, where events carry metadata, unsafe ordering."""
    if len({id(event) for event in events}) != len(events):
        raise _Abstain("The same capture was used more than once.")
    keys = ("ev", "experiment", "boot", "seq", "start_ms", "end_ms", "capture_loss")
    present = [tuple(key in event for key in keys) for event in events]
    if len(set(present)) != 1:
        raise _Abstain("Some captures are missing their order or timing details.")
    has = dict(zip(keys, present[0]))
    if not any(has.values()):
        return  # timing-only fixtures and recordings
    if not all(has.values()):
        raise _Abstain("Captures are missing their order or timing details.")
    if any(type(event[key]) is not str or not re.fullmatch(r"[0-9a-f]{32}", event[key])
           for event in events for key in ("experiment", "boot")):
        raise _Abstain("Capture details are invalid.")
    if any(not is_int(event[key]) or not lo <= event[key] <= hi
           for event in events for key, lo, hi in (
               ("seq", 1, 2**32 - 1), ("start_ms", 0, 2**53 - 1), ("end_ms", 0, 2**53 - 1))):
        raise _Abstain("Capture details are invalid.")
    if len({(event["experiment"], event["boot"]) for event in events}) != 1:
        raise _Abstain("Captures come from different experiments or restarts.")
    ordered = sorted(events, key=lambda event: event["seq"])
    if any(event["end_ms"] < event["start_ms"] for event in ordered):
        raise _Abstain("Capture times are invalid.")
    for before, after in zip(ordered, ordered[1:]):
        if before["seq"] == after["seq"]:
            raise _Abstain("The same capture was used more than once.")
        if after["start_ms"] - before["end_ms"] < MIN_SILENCE_MS:
            raise _Abstain("Two captures were too close together to be separate presses.")


def _read_training(training):
    """Return (profile, {temperature: parts}) from pairs that exactly agree."""
    if type(training) is not dict or not all(is_int(t) for t in training):
        raise ValueError("training must map whole-number temperatures to capture pairs")
    if any(type(pair) not in (list, tuple) for pair in training.values()):
        raise ValueError("each temperature needs a list of two raw captures")
    if any(not -32768 <= t <= 32767 for t in training):
        raise ValueError("training temperatures must fit in 16 bits")
    if len(training) > MAX_TEMPERATURES:
        raise _Abstain("Too many temperatures were taught.")
    if any(len(pair) != 2 for pair in training.values()):
        raise _Abstain("Each temperature needs exactly two separate presses.")
    if len(training) < MIN_TAUGHT:
        raise _Abstain("Teach at least three different temperatures.")

    temperatures = sorted(training)
    events = [event for t in temperatures for event in training[t]]
    try:
        for event in events:
            raw_timings(event)
    except ValueError as error:
        raise _Abstain(f"A capture can't be used: {error}.") from None
    _check_independent(events)
    try:
        profile = make_profile(events)
        frames = {}
        for t in temperatures:
            first, second = (_frame_timings(event["timings"], profile) for event in training[t])
            if first != second:
                raise _Abstain(f"The two presses for {t}°C don't match.")
            frames[t] = first
    except ValueError as error:
        raise _Abstain(f"The captures are noisy or unsupported: {error}.") from None
    if len({tuple(parts) for parts in frames.values()}) != len(frames):
        raise _Abstain("Two temperatures sent the same signal, so check the labels.")
    return profile, frames


# --- Hypothesis search -----------------------------------------------------

def _value(bits, start, width, msb):
    chunk = bits[start:start + width]
    if not msb:
        chunk = chunk[::-1]
    result = 0
    for bit in chunk:
        result = result << 1 | bit
    return result


def _mask(start, width):
    return ((1 << width) - 1) << start


def _bit_mask(positions):
    result = 0
    for position in positions:
        result |= 1 << position
    return result


class _Component:
    """A derived block: its position, varying inputs, and how to compute it."""

    __slots__ = ("start", "width", "cover", "needs", "rule")

    def __init__(self, start, width, needs, rule):
        self.start, self.width, self.rule = start, width, rule
        self.cover = _mask(start, width)
        self.needs = needs

    def input_mask(self):
        if self.rule[0] == "copy":
            return _mask(self.rule[1], self.width)
        _, units, unit, _, _ = self.rule
        return sum(_mask(start, unit) for start in units)

    def descriptor(self):
        kind, *rest = self.rule
        rest = [list(x) if type(x) is tuple else x for x in rest]
        return [kind, self.start, self.width, *rest]

    def compute(self, bits):
        width = self.width
        if self.rule[0] == "copy":
            _, source, invert = self.rule
            return [bit ^ invert for bit in bits[source:source + width]]
        kind, units, unit, msb, constant = self.rule
        limit = (1 << width) - 1
        total = 0
        for start in units:
            value = _value(bits, start, unit, msb)
            total = total ^ value if kind == "xor" else total + value
        if kind == "xor":
            result = (total ^ constant) & limit
        elif kind == "sum":
            result = (total + constant) & limit
        else:
            result = (constant - total) & limit
        order = range(width - 1, -1, -1) if msb else range(width)
        return [result >> i & 1 for i in order]

    def holds(self, bits):
        return self.compute(bits) == bits[self.start:self.start + self.width]


class _Field:
    """A trimmed number field."""

    __slots__ = ("start", "width", "msb", "k", "c", "cover")

    def __init__(self, start, width, msb, k, c):
        self.start, self.width, self.msb, self.k, self.c = start, width, msb, k, c
        self.cover = _mask(start, width)

    def key(self):
        return (self.start, self.width, self.msb, self.k, self.c)

    def compute(self, temperature):
        value = self.k * temperature + self.c
        if not 0 <= value < 1 << self.width:
            raise _Abstain("A number field would leave its range.")
        order = range(self.width - 1, -1, -1) if self.msb else range(self.width)
        return [value >> i & 1 for i in order]


class _Search:
    """Everything learned from training. No target is involved."""

    def __init__(self, profile, frames, budget):
        self.budget = budget
        self.temperatures = sorted(frames)
        self.lo, self.hi = self.temperatures[0], self.temperatures[-1]
        self.lengths = [part["bits"] for part in profile["parts"]]
        self.rows = [[int(bit) for part in frames[t] for bit in part]
                     for t in self.temperatures]
        self.count = len(self.rows[0])
        self.parts, start = [], 0
        for length in self.lengths:
            self.parts.append((start, length))
            start += length
        self.varying = _bit_mask(
            i for i in range(self.count) if len({row[i] for row in self.rows}) > 1)

        self.original_fields = {}
        fields = self._fields()
        if not fields:
            raise _Abstain("No supported number pattern fits the taught temperatures. "
                           "Check the labels.")
        components = self._components(fields)
        # Each entry is (field, components that can take part in a complete model).
        self.models = []
        self.witness = None
        for field in fields:
            taking_part = self._participants(field, components)
            if taking_part is not None:
                self.models.append((field, taking_part))
                if self.witness is None:
                    for original in self.original_fields[field.key()]:
                        witness = self._witness(original, taking_part)
                        if witness is not None:
                            self.witness = (original, witness)
                            break
        if self.witness is None:
            raise _Abstain("Some changing bits have no supported explanation. "
                           "Check the labels and that only the temperature changed.")

    def _windows(self, width):
        for start, length in self.parts:
            yield from range(start, start + length - width + 1)

    def _aligned(self, width):
        for start, length in self.parts:
            yield from range(start, start + length - width + 1, width)

    def _fields(self):
        found = {}
        for width in range(4, 9):
            for start in self._windows(width):
                self.budget.spend()
                if not _mask(start, width) & self.varying:
                    continue
                for msb in (False, True):
                    values = [_value(row, start, width, msb) for row in self.rows]
                    for k in (-2, -1, 1, 2):
                        self.budget.spend()
                        c = values[0] - k * self.temperatures[0]
                        if all(v == k * t + c for v, t in zip(values, self.temperatures)):
                            field = self._trim(start, width, msb, k, c)
                            found[field.key()] = field
                            self.original_fields.setdefault(field.key(), []).append(
                                _Field(start, width, msb, k, c))
        return [found[key] for key in sorted(found)]

    def _trim(self, start, width, msb, k, c):
        """Drop end bits that are constant for the whole taught range."""
        low, high = sorted((k * self.lo + c, k * self.hi + c))
        while width > 1 and low >> (width - 1) == high >> (width - 1):
            # The shared top bit is constant, so remove it from the value too.
            top = (low >> (width - 1)) << (width - 1)
            low, high, c = low - top, high - top, c - top
            width -= 1
            if msb:
                start += 1
        while width > 1 and k % 2 == 0:
            # Every value has the same lowest bit.
            k, c = k // 2, c >> 1
            width -= 1
            if not msb:
                start += 1
        return _Field(start, width, msb, k, c)

    def _components(self, fields):
        # Bits that could change at some temperature: varying bits, the rest of
        # any block that varied, and every candidate number field. Use both block
        # widths because a part can end in a nibble outside any aligned byte.
        active = self.varying
        for width in (8, 4):
            for start in self._aligned(width):
                if _mask(start, width) & self.varying:
                    active |= _mask(start, width)
        for field in fields:
            active |= field.cover
        self.active = active

        found = []
        for width in (8, 4):
            blocks = list(self._aligned(width))
            found += self._copies(width, blocks)
            for unit in (8, 4):
                units = [s for s in self._aligned(unit) if _mask(s, unit) & active]
                found += self._checks(width, blocks, unit, units)
        return found

    def _copies(self, width, blocks):
        sources = {}
        for start in self._windows(width):
            self.budget.spend()
            if _mask(start, width) & self.varying:
                key = tuple(tuple(row[start:start + width]) for row in self.rows)
                sources.setdefault(key, []).append(start)
        found = []
        for block in blocks:
            cover = _mask(block, width)
            if not cover & self.varying:
                continue
            for invert in (0, 1):
                key = tuple(tuple(bit ^ invert for bit in row[block:block + width])
                            for row in self.rows)
                for source in sources.get(key, ()):
                    self.budget.spend()
                    needs = _mask(source, width)
                    if not needs & cover:
                        self.budget.add_component()
                        found.append(_Component(block, width, needs & self.varying,
                                                ("copy", source, invert)))
        return found

    def _checks(self, width, blocks, unit, units):
        """Find every check by matching how it and its inputs changed."""
        limit = (1 << width) - 1
        found = []
        for msb in (False, True):
            targets = {}
            for block in blocks:
                self.budget.spend()
                values = [_value(row, block, width, msb) for row in self.rows]
                # Both signatures remove the unknown constant.
                added = tuple((v - values[0]) & limit for v in values)
                xored = tuple(v ^ values[0] for v in values)
                targets.setdefault(("add", added), []).append((block, values[0]))
                targets.setdefault(("xor", xored), []).append((block, values[0]))
            columns = [[_value(row, start, unit, msb) for row in self.rows]
                       for start in units]
            for first in range(len(units)):
                sums = [0] * len(self.rows)
                xors = [0] * len(self.rows)
                needs = 0
                for last in range(first, len(units)):
                    self.budget.spend()
                    for i, value in enumerate(columns[last]):
                        sums[i] += value
                        xors[i] ^= value
                    needs |= _mask(units[last], unit) & self.varying
                    if not needs:
                        continue
                    chosen = tuple(units[first:last + 1])
                    begin, end = units[first], units[last] + unit
                    signatures = (
                        ("sum", "add", tuple((s - sums[0]) & limit for s in sums)),
                        ("negsum", "add", tuple((sums[0] - s) & limit for s in sums)),
                        ("xor", "xor", tuple((x ^ xors[0]) & limit for x in xors)),
                    )
                    for kind, group, signature in signatures:
                        for block, value in targets.get((group, signature), ()):
                            self.budget.spend()
                            if block + width > begin and block < end:
                                continue  # a check never includes itself
                            if kind == "sum":
                                constant = (value - sums[0]) & limit
                            elif kind == "negsum":
                                constant = (value + sums[0]) & limit
                            else:
                                constant = (value ^ xors[0]) & limit
                            self.budget.add_component()
                            found.append(_Component(
                                block, width, needs,
                                (kind, chosen, unit, msb, constant)))
        return found

    def _closure(self, known, components, banned=0):
        """Varying bits derivable from ``known`` without covering ``banned`` bits."""
        # Components with the same cover and inputs act the same way here.
        pending = {(c.cover, c.needs) for c in components if not c.cover & banned}
        changed = True
        while changed:
            changed = False
            for item in list(pending):
                self.budget.spend()
                cover, needs = item
                if not needs & ~known:
                    pending.discard(item)
                    if cover & ~known:
                        known |= cover
                        changed = True
        return known

    def _participants(self, field, components):
        """Conservative superset of components usable by a complete model."""
        usable = [c for c in components if not c.cover & field.cover]
        if self.varying & ~self._closure(field.cover, usable):
            return None
        # Both results depend only on which bits a block covers, so calculate
        # them once per block. The second is only used when the inputs are known.
        by_cover = {}
        kept = []
        for component in usable:
            self.budget.spend()
            cover = component.cover
            if cover not in by_cover:
                # Its inputs must be available without using the block itself.
                # Then the remaining varying bits must still be explainable.
                before = self._closure(field.cover, usable, cover)
                after = self._closure(before | cover, usable)
                by_cover[cover] = (before, not self.varying & ~after)
            before, complete = by_cover[cover]
            if complete and not component.needs & ~before:
                kept.append(component)
        return kept

    # --- Prediction --------------------------------------------------------

    def _witness(self, field, components):
        """Find one disjoint, acyclic explanation of every varying bit.

        Select disjoint output blocks first. For each partition, choose rules
        in dependency order, counting every input bit (even ones constant in
        training). Bits outside the chosen outputs are known constants or part
        of the number field. Optional outputs constant in every training row
        can be left constant when constructing a single witness.
        """
        by_cover = {}
        for c in components:
            self.budget.spend()
            if c.cover & self.varying and not c.cover & field.cover:
                by_cover.setdefault(c.cover, {}).setdefault(c.input_mask(), c)

        def ordered_rules(selected, outputs):
            chosen = []
            pending = list(selected)
            while pending:
                unresolved = []
                for cover in pending:
                    for inputs, component in by_cover[cover].items():
                        self.budget.spend()
                        if not inputs & outputs:
                            chosen.append(component)
                            outputs ^= cover
                            break
                    else:
                        unresolved.append(cover)
                if len(unresolved) == len(pending):
                    return None
                pending = unresolved
            return chosen

        def cover_rest(outputs, selected):
            self.budget.spend()
            missing = self.varying & ~(field.cover | outputs)
            if not missing:
                return ordered_rules(selected, outputs)
            first_bit = missing & -missing
            for cover in by_cover:
                self.budget.spend()
                if first_bit & cover and not outputs & cover:
                    result = cover_rest(outputs | cover, (*selected, cover))
                    if result is not None:
                        return result
            return None

        return cover_rest(0, ())

    def _candidate(self, temperature):
        """Evaluate the verified witness once in dependency order."""
        field, components = self.witness
        bits = list(self.rows[0])
        bits[field.start:field.start + field.width] = field.compute(temperature)
        for component in components:
            self.budget.spend()
            bits[component.start:component.start + component.width] = component.compute(bits)
        return bits

    def disagreements(self, temperature, bits):
        """Count conflicts with ``bits`` over every participating component."""
        conflicts = 0
        changed = _bit_mask(
            i for i in range(self.count)
            if bits[i] != self.rows[0][i] and not self.varying >> i & 1)
        if changed & ~self.active:
            conflicts += 1
        for field, components in self.models:
            self.budget.spend()
            if field.compute(temperature) != bits[field.start:field.start + field.width]:
                conflicts += 1
            for component in components:
                self.budget.spend()
                if not component.holds(bits):
                    conflicts += 1
            # If a complete model can leave a changed bit alone, it predicts the
            # old constant there and so disagrees.
            remaining = changed & ~field.cover
            while remaining:
                bit = remaining & -remaining
                remaining ^= bit
                if not self.varying & ~self._closure(field.cover, components, bit):
                    conflicts += 1
        return conflicts

    def predict(self, temperature):
        """Return (parts, 0) when unanimous, otherwise (None, conflict count)."""
        bits = self._candidate(temperature)
        conflicts = self.disagreements(temperature, bits)
        if conflicts:
            return None, conflicts
        if bits in self.rows:
            raise _Abstain("The predicted signal matches a taught temperature.")
        return ["".join(str(bit) for bit in bits[start:start + length])
                for start, length in self.parts], 0

    def model_hash(self):
        """Bind the field candidates, rule descriptors and base training values."""
        models = []
        rule_hashes = {}
        for field, components in self.models:
            for c in components:
                self.budget.spend()
                if c not in rule_hashes:
                    rule_hashes[c] = digest(c.descriptor())
            models.append({
                "field": field.key(),
                "original_fields": sorted(f.key() for f in self.original_fields[field.key()]),
                "derived": digest(sorted(rule_hashes[c] for c in components)),
            })
        return digest({
            "solver_version": SOLVER_VERSION,
            "parts": self.lengths,
            "range": [self.lo, self.hi],
            "base": "".join(map(str, self.rows[0])),
            "varying": format(self.varying, "x"),
            "models": models,
        })


# --- Public functions ------------------------------------------------------

def _abstain(reason, next_temperature=None):
    return {"status": "ABSTAIN", "reason": reason, "next_temperature": next_temperature}


def _suggest(search, target):
    """Temperature where the explanations disagree most, excluding the target."""
    best = None
    for temperature in range(search.lo + 1, search.hi):
        if temperature == target or temperature in search.temperatures:
            continue
        try:
            parts, conflicts = search.predict(temperature)
        except _Abstain:
            continue
        if parts is None:
            rank = (-conflicts, abs(temperature - target), temperature)
            if best is None or rank < best:
                best = rank
    return best[2] if best else None


def _first_suggestion(training, target):
    """With under three labels, suggest the middle of the widest open gap."""
    taught = sorted(training)
    best = None
    for low, high in zip(taught, taught[1:]):
        options = [t for t in range(low + 1, min(high, low + 130)) if t != target]
        if options:
            middle = min(options, key=lambda t: (abs(2 * t - low - high), t))
            if best is None or high - low > best[0]:
                best = (high - low, middle)
    return best[1] if best else None


def _solve(training, target, steps, seconds):
    if not is_int(target):
        raise ValueError("target must be a whole-number temperature")
    budget = _Budget(steps, seconds)
    try:
        profile, frames = _read_training(training)
        if target in frames:
            return _abstain(f"{target}°C was already taught.")
        if not min(frames) < target < max(frames):
            return _abstain("Only temperatures between the lowest and highest taught "
                            "can be predicted.")
        if max(frames) - min(frames) > MAX_TEMPERATURES:
            return _abstain("The taught temperature range is too wide.")
        search = _Search(profile, frames, budget)
        parts, _ = search.predict(target)
        if parts is None:
            return _abstain("More than one supported explanation fits, and they "
                            "predict different signals.", _suggest(search, target))
        model_hash = search.model_hash()
        budget.check_time()
        return {"status": "PREDICTED", "parts": parts, "profile": profile,
                "model_hash": model_hash}
    except _Abstain as reason:
        suggestion = None
        if type(training) is dict and len(training) < MIN_TAUGHT:
            suggestion = _first_suggestion(training, target)
        return _abstain(str(reason), suggestion)


def solve(training, target):
    """Predict the complete frame for an untaught, in-range temperature.

    ``training`` maps each whole-number temperature to two separate raw events.
    Returns PREDICTED (with parts, profile and model_hash) or ABSTAIN (with a
    reason and next_temperature). Raises ValueError only for misused arguments.
    """
    return _solve(training, target, MAX_SEARCH_STEPS, MAX_WALL_SECONDS)


def build_matcher(training, lo, hi):
    """Return PGM bytes with one row for every temperature from lo to hi.

    Raises ValueError if any temperature in the range is neither taught nor
    predicted. It never returns part of a range.
    """
    if not is_int(lo) or not is_int(hi) or lo > hi:
        raise ValueError("matcher range must be ordered whole numbers")
    if hi - lo + 1 > MAX_ROWS:
        raise ValueError("a matcher can cover at most 16 temperatures")
    try:
        budget = _Budget(MAX_SEARCH_STEPS, MAX_WALL_SECONDS)
        profile, frames = _read_training(training)
        if lo < min(frames) or hi > max(frames):
            raise ValueError("the range goes outside the taught temperatures")
        if max(frames) - min(frames) > MAX_TEMPERATURES:
            raise ValueError("the taught temperature range is too wide")
        search = None
        rows = []
        for temperature in range(lo, hi + 1):
            parts = frames.get(temperature)
            if parts is None:
                if search is None:
                    search = _Search(profile, frames, budget)
                parts, _ = search.predict(temperature)
                if parts is None:
                    raise ValueError(
                        f"{temperature}°C can't be predicted: the explanations disagree")
            rows.append((temperature, parts))
        budget.check_time()
    except _Abstain as reason:
        raise ValueError(f"the matcher can't be built: {reason}") from None
    return encode_matcher(profile, rows)
