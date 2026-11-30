"""Solver behaviour on small synthetic remotes invented for these tests."""
import copy
import itertools
import random
import re

import pytest

from polyglot import predict
from polyglot.predict import solver

TAUGHT = (18, 21, 28)


def bits(value, width, msb=False):
    text = format(value, f"0{width}b")
    return text if msb else text[::-1]


def to_raw(parts, rng=None, jitter=0.0, bias=0, header=(4400, 2200), gap=8000):
    ideal = []
    for number, part in enumerate(parts):
        if number:
            ideal.append(gap)
        ideal += header
        for bit in part:
            ideal += (550, 1650 if bit == "1" else 550)
        ideal.append(550)
    timings = []
    for index, value in enumerate(ideal):
        value += bias if index % 2 == 0 else -bias
        if rng:
            value = rng.gauss(value, jitter * value)
        timings.append(max(50, round(value)))
    return {"timings": timings, "overflow": False}


def teach(remote, temperatures=TAUGHT, seed=1, jitter=0.03, **options):
    rng = random.Random(seed)
    return {t: [to_raw(remote(t), rng, jitter, **options) for _ in range(2)]
            for t in temperatures}


def with_metadata(training):
    """Add the event details that Node A sends, with well-separated presses."""
    seq = 0
    for t in training:
        for event in training[t]:
            seq += 1
            event.update(ev="raw", experiment="cd" * 16, boot="ab" * 16, seq=seq,
                         start_ms=seq * 2000, end_ms=seq * 2000 + 100, capture_loss=False)
    return training


# Temperature byte, its inverse, then a byte sum.
def summed(t):
    data = [0x5A, t, 0x31, 0x80]
    return ["".join(bits(x, 8) for x in (*data, sum(data) & 0xFF))]


def complemented(t):
    data = [0xB2, 0x4D, t * 2 + 1, 0xFF - (t * 2 + 1)]
    return ["".join(bits(x, 8, True) for x in data)]


def xored(t):
    data = [0x37, 0xC0 | (t - 16), 0x15]
    return ["".join(bits(x, 8, True) for x in (*data, data[0] ^ data[1] ^ data[2]))]


def falling(t):
    value = 40 - t
    return ["".join(bits(x, 8) for x in (0x93, value, 0xFF - value))]


def repeated_part(t):
    body = "".join(bits(x, 8) for x in (0x6C, t, 0xFF - t))
    return [body, body]


EASY = [complemented, falling, repeated_part]


@pytest.mark.parametrize("remote", EASY)
@pytest.mark.parametrize("bias", [0, 80])
def test_clear_patterns_predict_the_complete_frame(remote, bias):
    training = teach(remote, bias=bias)
    for target in (19, 20, 22, 23, 24, 25, 26, 27):
        result = predict.solve(training, target)
        assert result["status"] == "PREDICTED", (target, result)
        assert result["parts"] == remote(target)
        assert set(result) == {"status", "parts", "profile", "model_hash"}
        assert re.fullmatch("[0-9a-f]{64}", result["model_hash"])


@pytest.mark.parametrize("remote", [*EASY, summed, xored])
@pytest.mark.parametrize("taught", [TAUGHT, (18, 19, 21, 24, 28), (17, 22, 30)])
def test_every_answer_is_right_even_when_some_abstain(remote, taught):
    training = teach(remote, taught)
    for target in range(taught[0] + 1, taught[-1]):
        if target in taught:
            continue
        result = predict.solve(training, target)
        if result["status"] == "PREDICTED":
            assert result["parts"] == remote(target)
        else:
            assert result["next_temperature"] != target
            assert result["next_temperature"] not in taught


@pytest.mark.parametrize("remote", [summed, xored])
def test_checksums_are_solved_for_some_target(remote):
    training = teach(remote, (18, 19, 21, 24, 28))
    statuses = [predict.solve(training, t)["status"] for t in (20, 22, 23, 25, 26, 27)]
    assert "PREDICTED" in statuses


def test_model_hash_is_deterministic_and_target_independent():
    training = teach(complemented)
    first, again, other = (predict.solve(training, t) for t in (25, 25, 23))
    assert first["model_hash"] == again["model_hash"] == other["model_hash"]
    assert first["profile"] == other["profile"]


def test_ambiguous_pattern_abstains_and_suggests_a_different_temperature():
    # All taught values are even, so t + 1 and t ^ 1 both fit the check byte.
    # They agree on even temperatures and differ on odd ones.
    def check(t):
        return ["".join(bits(x, 8, True) for x in (0x50, t, t + 1))]

    training = teach(check, (18, 20, 26))
    for target in (19, 21, 23, 25):
        result = predict.solve(training, target)
        assert result["status"] == "ABSTAIN"
        assert "More than one" in result["reason"]
        assert result["next_temperature"] in {19, 21, 23, 25} - {target}
        with pytest.raises(ValueError, match="disagree"):
            predict.build_matcher(training, 18, target)

    # Teaching the suggested temperature settles it.
    suggested = predict.solve(training, 23)["next_temperature"]
    more = {**training, **teach(check, (suggested,), seed=9)}
    assert predict.solve(more, 23)["parts"] == check(23)


def _cells_search(rows):
    """Build a search directly from frames, without timing."""
    profile = {"parts": [{"bits": len(p)} for p in next(iter(rows.values()))]}
    return solver._Search(profile, rows, solver._Budget(1_000_000, 10))


def test_nibble_and_byte_checks_are_both_considered():
    # Only the check's low nibble changes in training, so a nibble check with a
    # constant high nibble and a byte check both fit. Neither hides the other.
    def remote(t):
        return [bits(0x10 | (t - 16), 8, True) + bits((t - 16 + 2) & 0xFF, 8, True)]

    rows = {t: remote(t) for t in (18, 21, 28)}
    search = _cells_search(rows)
    widths = {c.width for _, components in search.models for c in components
              if c.start <= 12 < c.start + c.width}
    assert widths == {4, 8}


def test_one_conflicting_component_is_enough_to_abstain():
    rows = {t: complemented(t) for t in TAUGHT}
    search = _cells_search(rows)
    assert search.predict(25)[0] == complemented(25)
    field, components = search.models[0]
    wrong = solver._Component(0, 8, 0, ("copy", 8, 0))
    search.models[0] = (field, [*components, wrong])
    parts, conflicts = search.predict(25)
    assert parts is None and conflicts >= 1


def test_search_limit_abstains():
    training = teach(complemented)
    result = solver._solve(training, 25, steps=100, seconds=10)
    assert result["status"] == "ABSTAIN" and "search limit" in result["reason"]
    result = solver._solve(training, 25, steps=10**9, seconds=-1)
    assert result["status"] == "ABSTAIN" and "time limit" in result["reason"]


def test_component_limit_abstains_instead_of_dropping_hypotheses(monkeypatch):
    monkeypatch.setattr(solver, "MAX_COMPONENTS", 1)
    result = predict.solve(teach(complemented), 25)
    assert result["status"] == "ABSTAIN" and "component limit" in result["reason"]


def test_public_limits_also_apply_to_the_matcher(monkeypatch):
    monkeypatch.setattr(solver, "MAX_SEARCH_STEPS", 100)
    with pytest.raises(ValueError, match="search limit"):
        predict.build_matcher(teach(complemented), 18, 23)


@pytest.mark.parametrize("target", [17, 18, 21, 28, 29])
def test_taught_and_out_of_range_targets_are_refused(target):
    result = predict.solve(teach(complemented), target)
    assert result["status"] == "ABSTAIN"


@pytest.mark.parametrize("target", [25.0, "25", True, None])
def test_target_must_be_an_integer(target):
    with pytest.raises(ValueError):
        predict.solve(teach(complemented), target)


def test_training_must_be_well_formed():
    for bad in (None, [], {"18": []}, {True: []}, {18: None}):
        with pytest.raises(ValueError):
            predict.solve(bad, 25)


def test_too_few_temperatures_abstains_with_a_safe_suggestion():
    result = predict.solve(teach(complemented, (18, 28)), 23)
    assert result["status"] == "ABSTAIN"
    assert 18 < result["next_temperature"] < 28
    assert result["next_temperature"] != 23
    assert predict.solve({}, 23)["next_temperature"] is None


def test_each_temperature_needs_two_matching_separate_presses():
    training = teach(complemented)
    single = {**training, 21: training[21][:1]}
    assert "exactly two" in predict.solve(single, 25)["reason"]

    event = training[21][0]
    reused = {**training, 21: [event, event]}
    assert "more than once" in predict.solve(reused, 25)["reason"]

    mixed = {**training, 21: [training[21][0], to_raw(complemented(22))]}
    assert "don't match" in predict.solve(mixed, 25)["reason"]


def test_event_metadata_is_checked():
    good = with_metadata(teach(complemented))
    assert predict.solve(good, 25)["status"] == "PREDICTED"

    def broken(change):
        training = copy.deepcopy(good)
        change(training)
        result = predict.solve(training, 25)
        assert result["status"] == "ABSTAIN"
        with pytest.raises(ValueError):
            predict.build_matcher(training, 18, 23)

    broken(lambda t: t[21][1].update(seq=t[21][0]["seq"]))
    broken(lambda t: t[21][1].update(boot="00" * 16))
    broken(lambda t: t[21][1].update(experiment="00" * 16))
    broken(lambda t: t[21][1].update(start_ms=t[21][0]["end_ms"] + 699))
    broken(lambda t: t[21][1].update(capture_loss=True))
    broken(lambda t: t[21][1].update(overflow=True))
    broken(lambda t: t[21][1].update(seq=True))
    broken(lambda t: t[18][0].update(seq=0))
    broken(lambda t: t[28][1].update(seq=2**32))
    broken(lambda t: t[28][1].update(end_ms=2**53))
    for event_details in ({"boot": "not-a-boot-id"}, {"experiment": ""}):
        broken(lambda t: [event.update(event_details) for pair in t.values() for event in pair])
    broken(lambda t: t[21][1].pop("seq"))
    broken(lambda t: [event.pop("capture_loss") for pair in t.values() for event in pair])

    exact = copy.deepcopy(good)
    exact[21][1]["start_ms"] = exact[21][0]["end_ms"] + 700
    assert predict.solve(exact, 25)["status"] == "PREDICTED"


@pytest.mark.parametrize("taught", [TAUGHT, (18, 19, 21, 24, 28)])
def test_inconsistent_labels_never_give_an_answer(taught):
    """Skip identity and full reversal, as a reversed order can be a real pattern."""
    for remote in (complemented, summed):
        orders = [p for p in itertools.permutations(taught)
                  if p not in (taught, taught[::-1])]
        for order in random.Random(5).sample(orders, min(12, len(orders))):
            # Check that no supported slope could make this order valid.
            steps = {(b - a, y - x) for (a, b), (x, y) in
                     zip(itertools.pairwise(taught), itertools.pairwise(order))}
            assert not any(all(dy * 1 == k * dx or 2 * dy == k * dx for dx, dy in steps)
                           for k in (-2, -1, 1, 2))
            training = teach(remote, taught)
            shuffled = {t: training[source] for t, source in zip(taught, order)}
            target = next(t for t in range(taught[0] + 1, taught[-1]) if t not in taught)
            assert predict.solve(shuffled, target)["status"] == "ABSTAIN", order


def test_reversed_labels_are_a_valid_pattern_when_evenly_spaced():
    # Not counted as a wrong label, as documented in the specification.
    training = teach(complemented, (18, 23, 28))
    flipped = {18: training[28], 23: training[23], 28: training[18]}
    result = predict.solve(flipped, 20)
    assert result["status"] in ("PREDICTED", "ABSTAIN")


def test_same_signal_for_two_temperatures_abstains():
    training = teach(lambda t: complemented(min(t, 21)))
    assert "same signal" in predict.solve(training, 25)["reason"]


def test_clock_or_counter_bits_abstain():
    clock = {18: 0x05, 21: 0x3C, 28: 0x12, 24: 0x71, 19: 0x0B}

    def remote(t):
        return [complemented(t)[0] + bits(clock[t], 8)]

    for taught in (TAUGHT, (18, 19, 21, 24, 28)):
        assert predict.solve(teach(remote, taught), 25)["status"] == "ABSTAIN"


def test_toggle_bit_between_presses_abstains():
    rng = random.Random(3)
    training = {t: [to_raw([complemented(t)[0] + toggle + "0110011"], rng, 0.03)
                    for toggle in "01"] for t in TAUGHT}
    assert predict.solve(training, 25)["status"] == "ABSTAIN"


def test_random_frames_never_give_an_answer():
    rng = random.Random(11)
    for _ in range(25):
        table = {t: ["".join(rng.choice("01") for _ in range(48))] for t in TAUGHT}
        assert predict.solve(teach(table.__getitem__), 25)["status"] == "ABSTAIN"


def test_different_lengths_or_parts_abstain():
    longer = teach(lambda t: [complemented(t)[0] + ("01" if t == 28 else "")])
    assert predict.solve(longer, 25)["status"] == "ABSTAIN"

    def moved(t):
        body = complemented(t)[0]
        cut = 16 if t == 28 else 8
        return [body[:cut], body[cut:]]

    assert predict.solve(teach(moved), 25)["status"] == "ABSTAIN"


@pytest.mark.parametrize("jitter", [0.08, 0.12])
def test_noisy_presses_never_give_a_wrong_answer(jitter):
    for remote, seed in itertools.product([*EASY, summed, xored], range(4)):
        result = predict.solve(teach(remote, seed=seed, jitter=jitter), 25)
        if result["status"] == "PREDICTED":
            assert result["parts"] == remote(25)


def test_solver_does_not_change_its_input():
    training = with_metadata(teach(complemented))
    before = copy.deepcopy(training)
    predict.solve(training, 25)
    predict.build_matcher(training, 18, 23)
    assert training == before


def test_matcher_contains_taught_and_predicted_rows():
    training = teach(complemented)
    payload = predict.build_matcher(training, 18, 23)
    profile, rows = predict.decode_matcher(payload)
    assert rows == [(t, complemented(t)) for t in range(18, 24)]
    assert profile == predict.solve(training, 22)["profile"]
    for t in range(18, 24):
        assert predict.frame(to_raw(complemented(t)), profile) == complemented(t)


def test_matcher_refuses_any_uncovered_temperature():
    training = teach(complemented)
    for lo, hi in ((17, 23), (18, 29), (23, 18), (18, 34), (True, 23), (18.0, 23)):
        with pytest.raises(ValueError):
            predict.build_matcher(training, lo, hi)

    clock = {18: 0x05, 21: 0x3C, 28: 0x12}
    unexplained = teach(lambda t: [complemented(t)[0] + bits(clock[t], 8)])
    with pytest.raises(ValueError):
        predict.build_matcher(unexplained, 18, 23)
    # A range that only needs taught rows doesn't need the solver.
    assert predict.decode_matcher(predict.build_matcher(unexplained, 21, 21))[1] == [
        (21, [complemented(21)[0] + bits(clock[21], 8)])]


@pytest.mark.parametrize("remote", [*EASY, summed, xored])
def test_trimmed_number_fields_keep_the_same_values(remote):
    rows = {t: remote(t) for t in TAUGHT}
    search = _cells_search(rows)
    for field, _ in search.models:
        for t, row in zip(search.temperatures, search.rows):
            assert field.compute(t) == row[field.start:field.start + field.width]


def tail_nibble(t):
    # A 28-bit part: its last check nibble isn't inside an aligned byte.
    data = [0x2, 0x3, 0x0, 0x0, t - 15, 0x0]
    return ["".join(bits(x, 4, True) for x in (*data, sum(data) & 0xF))]


def test_check_nibble_at_the_end_of_a_part_can_change_a_constant_bit():
    # The check is 8, 11 and 2 in training. It wraps, so it isn't a number field,
    # and its second bit stays 0. At 22 the check is 12, which changes that bit.
    assert [tail_nibble(t)[0][24:] for t in TAUGHT] == ["1000", "1011", "0010"]
    assert tail_nibble(22)[0][24:] == "1100"
    result = predict.solve(teach(tail_nibble), 22)
    assert result["status"] == "PREDICTED", result
    assert result["parts"] == tail_nibble(22)


def test_dependency_results_do_not_depend_on_the_cache():
    # Compare the cached participation result with a direct calculation.
    for remote in (complemented, summed, xored, repeated_part):
        search = _cells_search({t: remote(t) for t in TAUGHT})
        for field, kept in search.models:
            usable = [c for c in search._components([f for f, _ in search.models])
                      if not c.cover & field.cover]
            expected = set()
            for c in usable:
                before = search._closure(field.cover, usable, c.cover)
                after = search._closure(before | c.cover, usable)
                if not c.needs & ~before and not search.varying & ~after:
                    expected.add(repr(c.descriptor()))
            assert {repr(c.descriptor()) for c in kept} == expected


def test_covering_every_bit_may_still_require_overlapping_or_cyclic_rules():
    # A copy into the lower nibble makes a third block available. That third
    # block allows a checksum to cover the entire byte. A proper model has to
    # choose the nibble or the byte; choosing both would overwrite the nibble.
    search = solver._Search.__new__(solver._Search)
    search.budget = solver._Budget(10000, 10)
    field = solver._Field(0, 4, False, 1, 0)
    search.varying = solver._bit_mask([0, 8, 12, 16])
    lower = solver._Component(8, 4, 1, ("copy", 0, 0))
    other = solver._Component(16, 4, 1 << 8, ("copy", 8, 0))
    entire = solver._Component(8, 8, 1 << 16, ("sum", (16,), 4, False, 0))
    components = [lower, other, entire]
    assert not search.varying & ~search._closure(field.cover, components)
    assert search._witness(field, components) is None

    # A distinct rule making the other block from the field resolves the cycle.
    root_copy = solver._Component(16, 4, 1, ("copy", 0, 0))
    assert search._witness(field, [*components, root_copy]) == [root_copy, entire]


def test_witness_dependency_order_counts_unchanged_input_bits():
    search = solver._Search.__new__(solver._Search)
    search.budget = solver._Budget(10000, 10)
    field = solver._Field(0, 4, False, 1, 0)
    search.varying = solver._bit_mask([0, 8, 16])
    # Each checksum takes the changing field and the training-constant high
    # nibble of the other byte. Checking only varying dependencies misses this.
    left = solver._Component(8, 8, 1, ("sum", (0, 20), 4, False, 0))
    right = solver._Component(16, 8, 1, ("sum", (0, 12), 4, False, 0))
    assert search._witness(field, [left, right]) is None
