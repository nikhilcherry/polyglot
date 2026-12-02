"""Wire-format tests: shared vectors, strict parsing, line limits, LoRa payloads, matcher/frame reference."""
import json
from pathlib import Path

import pytest

import polyglot
from polyglot import protocol as P
from polyglot import rules as R

V = Path(__file__).parent / "vectors"
SESSION = "a1" * 16


def vec(name):
    return json.loads((V / name).read_text())


def test_tests_use_this_worktree():
    assert str(Path(polyglot.__file__).resolve()).startswith(str(Path(__file__).resolve().parents[1]))


def test_passive_ir_status_accepts_only_known_wire_formats():
    status = {"ev": "reply", "ok": True, "req": 1, "session": SESSION,
              "seen": "0xB2BF40", "captures": 42, "last_count": 99}
    legacy = {**status, "send": 1, "result": "heard", "state": "0xB2BF40"}
    for reply in (status, legacy, {**legacy, "send": 0, "result": "none", "state": None}):
        assert P.validate_reply("ac_status", reply, req=1, session=SESSION) == status
    for reply in ({**status, "send": 0}, {**legacy, "setting": 24}, {**legacy, "send": False},
                  {**legacy, "result": []}, {**legacy, "state": None}, {**legacy, "seen": "invalid"},
                  {**legacy, "last_count": P.MAX_TIMINGS + 1}):
        with pytest.raises(P.ProtocolError):
            P.validate_reply("ac_status", reply, req=1, session=SESSION)
    for removed in ("ac_send", "ac_repeat", "ac_stop"):
        with pytest.raises(P.ProtocolError) as e:
            P.encode_request(removed, 1, SESSION)
        assert e.value.code == "unknown_op"


# ---------------------------------------------------------------- requests
def test_vector_valid_requests_parse():
    for m in vec("usb-v1.json")["valid"]:
        assert P.parse_request(P.dumps(m).encode()) == m


def test_vector_invalid_requests_rejected():
    for m in vec("usb-v1.json")["invalid"]:
        with pytest.raises(P.ProtocolError):
            P.parse_request(P.dumps(m).encode())


def test_no_command_can_send_ir():
    assert "tx" not in P.OPS and "servo" not in P.OPS and "code_get" not in P.OPS
    for op in ("tx", "send", "ir_send", "servo", "play", "press", "raw"):
        with pytest.raises(P.ProtocolError) as e:
            P.parse_request(P.dumps({"req": 1, "op": op, "session": SESSION}).encode())
        assert e.value.code == "unknown_op"
    for bad in (0, 1, 2, 239, 242, 255, True, "240", 240.0):
        with pytest.raises(P.ProtocolError):
            P.parse_request(P.dumps({"req": 1, "op": "action_run", "action": bad, "session": SESSION}).encode()
                            if not isinstance(bad, float) else b'{"req":1,"op":"action_run","action":240.0,"session":"%s"}' % SESSION.encode())


@pytest.mark.parametrize("raw,code", [
    (b'{"req":1,"op":"hello","session":"%s","extra":1}' % SESSION.encode(), "bad_request"),
    (b'{"req":1,"req":2,"op":"hello","session":"%s"}' % SESSION.encode(), "bad_json"),
    (b'{"req":1.0,"op":"hello","session":"%s"}' % SESSION.encode(), "bad_json"),
    (b'{"req":NaN,"op":"hello","session":"%s"}' % SESSION.encode(), "bad_json"),
    (b'{"req":true,"op":"hello","session":"%s"}' % SESSION.encode(), "bad_request"),
    (b'{"req":2147483648,"op":"hello","session":"%s"}' % SESSION.encode(), "bad_request"),
    (b'[1,2]', "bad_json"),
    (b'{"req":1,"op":"hello"', "bad_json"),
    (b'\xff\xfe', "bad_json"),
    (b'{"req":1,"op":"hello","session":"%s"} trailing' % SESSION.encode(), "bad_json"),
    (b'{"req":1,"op":"hello","session":"%s"}' % SESSION.upper().encode(), "bad_request"),
])
def test_strict_rejections(raw, code):
    with pytest.raises(P.ProtocolError) as e:
        P.parse_request(raw)
    assert e.value.code == code


def test_recoverable_req_is_reported_on_validation_failure():
    with pytest.raises(P.ProtocolError) as e:
        P.parse_request(P.dumps({"req": 77, "op": "code_put", "slot": 240, "session": SESSION,
                                 "code": {"proto": "SONY", "bits": 12, "value": "0xA90"}}).encode())
    assert e.value.req == 77 and e.value.code == "bad_slot"


def test_request_length_limit_is_512_bytes():
    base = {"req": 1, "op": "matcher_frame", "session": SESSION, "upload": "a" * 32, "offset": 0}
    ok = dict(base, data="ab" * 176)
    assert len(P.dumps(ok)) < 512
    P.parse_request(P.dumps(ok).encode())
    with pytest.raises(P.ProtocolError) as e:
        P.parse_request(b" " * 600 + P.dumps(ok).encode())
    assert e.value.code == "line_too_long"
    with pytest.raises(P.ProtocolError) as e:
        P.parse_request(P.dumps(dict(base, data="ab" * 177)).encode())
    assert e.value.code == "bad_length"


@pytest.mark.parametrize("code", [
    {"proto": "UNKNOWN", "bits": 12, "value": "0xA90"},
    {"proto": "HASH", "bits": 12, "value": "0xA90"},
    {"proto": "X_1", "bits": 12, "value": "0xA90"},
    {"proto": "sony", "bits": 12, "value": "0xA90"},
    {"proto": "SONY", "bits": 0, "value": "0x"},
    {"proto": "SONY", "bits": 65, "value": "0x0"},
    {"proto": "SONY", "bits": 12, "value": "0xa90"},       # lowercase
    {"proto": "SONY", "bits": 12, "value": "0xA9"},        # wrong digit count
    {"proto": "SONY", "bits": 10, "value": "0xFFF"},       # high bits set
    {"proto": "SONY", "bits": 12, "value": "A90"},
    {"proto": "A" * 25, "bits": 12, "value": "0xA90"},
    {"proto": "SONY", "bits": True, "value": "0x1"},
    {"proto": "SONY", "bits": 12, "value": "0xA90", "x": 1},
])
def test_code_validation_rejects(code):
    with pytest.raises(P.ProtocolError) as e:
        P.validate_code(code)
    assert e.value.code == "bad_code"


def test_code_validation_accepts_edges():
    assert P.validate_code({"proto": "NEC", "bits": 32, "value": "0x00FF45BA"})
    for proto, bits in [("SONY", 12), ("SONY", 15), ("SONY", 20), ("PANASONIC", 48),
                        ("SAMSUNG", 32), ("LG", 28)]:
        assert P.validate_code({"proto": proto, "bits": bits, "value": f"0x{(1 << bits) - 1:X}"})
    for proto, bits in [("JVC", 16), ("SONY", 1), ("NEC", 64)]:
        with pytest.raises(P.ProtocolError):
            P.validate_code({"proto": proto, "bits": bits, "value": f"0x{(1 << bits) - 1:X}"})


@pytest.mark.parametrize("rule,code", [
    ([1, 1, 1, 2, 240, 1], None),
    ([1, 32, 36, 1, 241, 1], None),
    ([1, 1, 0, 2, 240, 1], "missing_trigger"),
    ([1, 1, 37, 2, 240, 1], "bad_rule"),
    ([1, 0, 1, 2, 240, 1], "bad_rule"),
    ([1, 33, 1, 2, 240, 1], "bad_rule"),
    ([1, 1, 1, 3, 240, 1], "bad_rule"),
    ([1, 1, 1, 2, 239, 1], "bad_rule"),
    ([1, 1, 1, 2, 240, 0], "bad_rule"),
    ([1, 1, 1, 2, 240, 3], "bad_rule"),
    ([2, 1, 1, 2, 240, 1], "bad_rule"),
    ([1, 1, 1, 2, 240], "bad_rule"),
    ([1, 1, 1, 2, 240, 1, 0], "bad_rule"),
    ([1, 1, 1, 2, 240, True], "bad_rule"),
])
def test_rule_validation(rule, code):
    if code is None:
        assert P.validate_rule(rule) == rule
    else:
        with pytest.raises(P.ProtocolError) as e:
            P.validate_rule(rule)
        assert e.value.code == code


def test_rule_dest_depends_on_build():
    P.validate_rule([1, 1, 1, 2, 240, 1], dest=2)
    with pytest.raises(P.ProtocolError):
        P.validate_rule([1, 1, 1, 2, 240, 1], dest=1)


def test_matcher_request_limits():
    sha = "ab" * 32
    def mk(**kw):
        return P.dumps({"req": 1, "op": "matcher_begin", "session": SESSION, "slot": 33, "length": 10,
                        "sha256": sha, **kw}).encode()
    P.parse_request(mk())
    P.parse_request(mk(length=1246))
    for bad, code in ((dict(length=1247), "bad_length"), (dict(length=0), "bad_length"), (dict(slot=32), "bad_slot"),
                      (dict(slot=37), "bad_slot"), (dict(sha256="AB" * 32), "bad_checksum"),
                      (dict(sha256="ab" * 31), "bad_checksum")):
        with pytest.raises(P.ProtocolError) as e:
            P.parse_request(mk(**bad))
        assert e.value.code == code


def test_encode_request_refuses_what_node_refuses():
    assert P.encode_request("hello", 1, SESSION).endswith(b"\n")
    with pytest.raises(P.ProtocolError):
        P.encode_request("action_run", 1, SESSION, action=1)
    with pytest.raises(P.ProtocolError):
        P.encode_request("hello", 0, SESSION)
    with pytest.raises(P.ProtocolError):
        P.encode_request("hello", 2**31, SESSION)


def test_timeouts_per_contract():
    assert P.request_timeout("hello") == P.request_timeout("list") == 8.0
    assert P.request_timeout("rule_put") == P.request_timeout("code_put") == 5.0
    assert P.request_timeout("matcher_frame") == 3.0 and P.request_timeout("action_run") == 3.0


# ---------------------------------------------------------------- replies & events
def _reply_op(r):
    for op in ("hello", "list", "experiment_start", "code_put", "rule_put", "action_run"):
        try:
            P.validate_reply(op, r, req=r["req"], session=r["session"])
            return op
        except P.ProtocolError:
            continue
    return None


def test_vector_replies_validate_for_some_op():
    for r in vec("usb-v1.json")["replies"]:
        assert _reply_op(r) is not None, r


def test_reply_validation_failures():
    ok = {"session": SESSION, "ev": "reply", "req": 2, "ok": True, "slot": 1,
          "code": {"proto": "SONY", "bits": 12, "value": "0xA90"}}
    P.validate_reply("code_put", ok, req=2, session=SESSION)
    for mut in ({"req": 3}, {"session": "0" * 32}, {"extra": 1}, {"slot": 99}, {"ok": 1}):
        with pytest.raises(P.ProtocolError):
            P.validate_reply("code_put", {**ok, **mut}, req=2, session=SESSION)
    bad_err = {"session": SESSION, "ev": "reply", "req": 2, "ok": False, "error": "kaboom"}
    with pytest.raises(P.ProtocolError):
        P.validate_reply("code_put", bad_err, req=2, session=SESSION)
    P.validate_reply("code_put", {**bad_err, "error": "in_use"}, req=2, session=SESSION)


def test_echo_mismatch_is_unknown_result():
    f = {"slot": 1, "code": {"proto": "SONY", "bits": 12, "value": "0xA90"}}
    P.check_reply_matches("code_put", f, {"slot": 1, "code": f["code"]})
    for bad in ({"slot": 2, "code": f["code"]}, {"slot": 1, "code": {**f["code"], "value": "0xA91"}}):
        with pytest.raises(P.ProtocolError) as e:
            P.check_reply_matches("code_put", f, bad)
        assert e.value.code == "unknown_result"


def test_vector_events_validate():
    for e in vec("usb-v1.json")["events"]:
        P.validate_event(e)


@pytest.mark.parametrize("mut", [
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 0, "start_ms": 1, "end_ms": 2,
     "timings": [5], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 5, "end_ms": 2,
     "timings": [5], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [0], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [5.5], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [5] * 1024, "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "AB" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [5], "overflow": False, "capture_loss": False},
    {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 1, "start_ms": 1, "end_ms": 2,
     "timings": [5], "overflow": False},
    {"ev": "fire", "rule": 1, "action": 242, "request_id": "0" * 16, "stage": "sent"},
    {"ev": "fire", "rule": 1, "action": 240, "request_id": "0" * 16, "stage": "success"},
    {"ev": "fire", "rule": 1, "action": 240, "request_id": "0" * 16, "stage": "failed"},
    {"ev": "error", "error": "nope"},
    {"ev": "rx", "node": "B", "start_ms": 1, "end_ms": 2, "seq": None, "repeat": False,
     "code": {"proto": "SONY", "bits": 12, "value": "0xA90"}},
    {"ev": "mystery"},
])
def test_bad_events_rejected(mut):
    with pytest.raises(P.ProtocolError):
        P.validate_event(mut)


def test_raw_event_allows_1023_timings_and_16k_lines():
    ev = {"ev": "raw", "boot": "ab" * 16, "experiment": "cd" * 16, "seq": 4294967295, "start_ms": 2**53 - 1,
          "end_ms": 2**53 - 1, "timings": [4294967295] * 1023, "overflow": True, "capture_loss": True}
    P.validate_event(ev)
    assert 512 < len(P.dumps(ev)) < P.MAX_NODE_LINE_BYTES


# ---------------------------------------------------------------- line splitter
def test_splitter_basic_crlf_and_chunking():
    s = P.LineSplitter(512)
    out = s.feed(b'{"a":1}\r\n{"b"')
    assert out == [("line", b'{"a":1}')]
    assert s.feed(b':2}\n') == [("line", b'{"b":2}')]


def test_splitter_discards_overlong_through_lf_only():
    s = P.LineSplitter(16)
    out = s.feed(b"x" * 100)
    assert out == []  # nothing delivered, nothing buffered
    out = s.feed(b'{"chat":"hello"}\n{"ok":1}\n')
    # the rest of the rejected line (through its LF) is dropped; the next line survives
    assert out == [("overlong", b""), ("line", b'{"ok":1}')]


def test_splitter_memory_bounded():
    s = P.LineSplitter(64)
    for _ in range(1000):
        s.feed(b"y" * 1000)
    assert len(s._buf) <= 65


def test_splitter_exact_limit_accepted():
    s = P.LineSplitter(10)
    assert s.feed(b"a" * 10 + b"\n") == [("line", b"a" * 10)]
    assert s.feed(b"a" * 10 + b"\r") == []
    assert s.feed(b"\n") == [("line", b"a" * 10)]
    assert s.feed(b"a" * 11 + b"\n") == [("overlong", b"")]


# ---------------------------------------------------------------- LoRa
def test_lora_vectors():
    v = vec("lora-v1.json")
    rid = int(v["request_id"], 16)
    fire = P.Fire(2, v["action"], v["rule"], rid)
    assert P.encode_fire(fire).hex() == v["fire_hex"]
    assert P.decode_fire(bytes.fromhex(v["fire_hex"])) == fire
    res = P.Result(1, v["rule"], 1, rid, 0x0102)
    assert P.encode_result(res).hex() == v["result_hex"]
    assert P.decode_result(bytes.fromhex(v["result_hex"])) == res
    assert v["fire_seq"] == 258 == 0x0102
    for h in v["invalid"]:
        b = bytes.fromhex(h)
        with pytest.raises(ValueError):
            (P.decode_fire if b[0] == 3 else P.decode_result)(b)


def test_lora_statuses_fail_closed():
    rid = P.make_request_id(1, 1)
    for st in (0, 2, 127, 133, 255):
        with pytest.raises(ValueError):
            P.encode_result(P.Result(1, 1, st, rid, 0))
        b = bytearray(P.encode_result(P.Result(1, 1, 1, rid, 0)))
        b[3] = st
        with pytest.raises(ValueError):
            P.decode_result(bytes(b))
    for st in P.RESULT_STATUSES:
        P.decode_result(P.encode_result(P.Result(1, 1, st, rid, 7)))


def test_lora_fire_rejects_bad_fields():
    rid = P.make_request_id(1, 1)
    good = P.encode_fire(P.Fire(2, 240, 1, rid))
    for i, val in ((2, 0x20), (4, 2), (0, 4), (1, 0)):
        b = bytearray(good)
        b[i] = val
        with pytest.raises(ValueError):
            P.decode_fire(bytes(b))
    for bad in (good[:-1], good + b"\0", b"", good[:5]):
        with pytest.raises(ValueError):
            P.decode_fire(bad)
    with pytest.raises(ValueError):
        P.make_request_id(0, 1)
    with pytest.raises(ValueError):
        P.make_request_id(1, 0)
    with pytest.raises(ValueError):
        P.decode_fire(bytes([3, 2, 240, 1, 1]) + (5).to_bytes(8, "big"))  # epoch 0


# ---------------------------------------------------------------- frame + matcher reference
def test_frame_vectors_match_reference_framing():
    v = vec("frame-v1.json")
    for c in v["cases"]:
        pf = v["profiles"][c["profile"]]
        table = R.parse_matcher(R.encode_matcher(pf, [(1, ["0" * p["bits"] for p in pf["parts"]])]))
        assert R.frame_timings(c["raw"]["timings"], c["raw"]["overflow"], table) == c["expected"], c["name"]


def test_matcher_vector_bytes_and_hash():
    v = vec("matcher-v1.json")
    pf = vec("frame-v1.json")["profiles"][v["profile"]]
    payload = R.encode_matcher(pf, [(t, p) for t, p in v["rows"]])
    assert payload.hex() == v["hex"]
    assert R.matcher_sha256(payload) == v["sha256"]
    t = R.parse_matcher(bytes.fromhex(v["hex"]))
    assert [r[0] for r in t.rows] == [18, 19]
    assert t.classify([4000, 1800, 500, 500, 500, 1400, 500, 1400, 500]) == 18
    assert t.classify([4000, 1800, 500, 1400, 500, 500, 500, 500, 500]) == 19
    assert t.classify([4000, 1800, 500, 1400, 500, 1400, 500, 1400, 500]) is None  # other bits: ignored


def _payload():
    return bytearray(bytes.fromhex(vec("matcher-v1.json")["hex"]))


@pytest.mark.parametrize("edit", [
    lambda b: b.__setitem__(slice(0, 3), b"XXX"),
    lambda b: b.__setitem__(3, 2),                      # version
    lambda b: b.__setitem__(4, 0),                      # no parts
    lambda b: b.__setitem__(4, 9),
    lambda b: b.__delitem__(slice(len(b) - 1, len(b))),  # truncated
    lambda b: b.extend(b"\0"),                          # trailing byte
    lambda b: b.__setitem__(-1, b[-1] | 1),             # nonzero padding bit
    lambda b: b.__setitem__(39, 0x80),    # flags/bits corrupt
])
def test_matcher_payload_rejections(edit):
    b = _payload()
    edit(b)
    with pytest.raises(P.ProtocolError):
        R.parse_matcher(bytes(b))


def test_matcher_rejects_duplicates_order_and_overlarge():
    pf = vec("frame-v1.json")["profiles"]["single"]
    with pytest.raises(ValueError):
        R.encode_matcher(pf, [(18, ["011"]), (19, ["011"])])    # same frame, two temperatures
    p = R.encode_matcher(pf, [(18, ["011"]), (19, ["100"])])
    b = bytearray(p)
    b[-6:-3], b[-3:] = bytes(b[-3:]), bytes(b[-6:-3])           # rows out of order
    with pytest.raises(P.ProtocolError):
        R.parse_matcher(bytes(b))
    with pytest.raises(ValueError):
        R.encode_matcher({**pf, "parts": [{**pf["parts"][0], "bits": 5}]},
                         [(t, [f"{t:05b}"]) for t in range(17)])
    with pytest.raises(P.ProtocolError) as e:
        R.parse_matcher(b"\0" * 1247)
    assert e.value.code == "bad_length"


def test_matcher_rejection_band_and_gap_ordering_enforced():
    pf = dict(vec("frame-v1.json")["profiles"]["single"])
    pf["zero"] = [380, 1300]  # overlaps the one window: no rejection band
    with pytest.raises(ValueError):
        R.encode_matcher(pf, [(18, ["011"])])
    pf = dict(vec("frame-v1.json")["profiles"]["single"])
    pf["gap"] = [1600, 12000]  # one window must end before gap starts
    with pytest.raises(ValueError):
        R.encode_matcher(pf, [(18, ["011"])])


def test_framing_edge_cases():
    v = vec("frame-v1.json")
    pf = v["profiles"]["single"]
    t = R.parse_matcher(R.encode_matcher(pf, [(1, ["011"])]))
    good = [4000, 1800, 500, 500, 500, 1400, 500, 1400, 500]
    assert R.frame_timings(good, False, t) == ["011"]
    assert R.frame_timings(good + [500], False, t) is None          # surplus
    assert R.frame_timings([], False, t) is None
    assert R.frame_timings(good, True, t) is None                   # overflow flag
    assert R.frame_timings([4000] + good[1:], False, t) == ["011"]
    assert R.frame_timings([3499] + good[1:], False, t) is None     # header mark just outside
    assert R.frame_timings(good[:8] + [701], False, t) is None      # stop mark outside window
    assert R.frame_timings([x for x in good[:-1]] + [650], False, t) == ["011"]  # inclusive bound


def test_timing_count_and_1023_limit():
    pf = {"version": 1, "mark": [400, 650], "zero": [380, 680], "one": [1200, 1700], "gap": [4200, 12000],
          "parts": [{"bits": 512, "header": None, "stop": True}]}
    with pytest.raises(ValueError):  # 2*512+1 = 1025 durations > 1023
        R.encode_matcher(pf, [(1, ["0" * 512])])
    pf["parts"][0]["bits"] = 511
    t = R.parse_matcher(R.encode_matcher(pf, [(1, ["0" * 511])]))
    assert t.timing_count() == 1023


def test_hello_and_storage_schemas_fail_closed():
    hello = vec("usb-v1.json")["replies"][0]
    for mutate in ({"capture_idle_us": 49999}, {"req": True}, {"store_state": "corrupt"}):
        with pytest.raises(P.ProtocolError):
            P.validate_reply("hello", {**hello, **mutate}, req=1, session=hello["session"])
    reply = next(r for r in vec("usb-v1.json")["replies"] if "codes" in r)
    code = {"slot": 1, "code": {"proto": "NEC", "bits": 32, "value": "0x00000000"}}
    table = {"slot": 33, "sha256": "00" * 32}
    for mutate in ({"rules": [[1, 1, 1, 2, 240, 1]]}, {"codes": [code, code]}, {"matchers": [table, table]}):
        with pytest.raises(P.ProtocolError):
            P.validate_reply("list", {**reply, **mutate}, req=reply["req"], session=reply["session"])


def test_profile_requires_supported_idle_gap_and_signal_separation():
    pf = vec("frame-v1.json")["profiles"]["single"]
    for patch in ({"gap": [4200, 50000]}, {"one": [681, 1300]}, {"one": [700, 750]}):
        with pytest.raises(ValueError):
            R.encode_matcher({**pf, **patch}, [(18, ["011"])])
