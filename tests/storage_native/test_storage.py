"""Real node USB dispatch, NOR snapshots, and cold-boot matching on the host."""
import contextlib
import hashlib
import json
from pathlib import Path
import subprocess
import struct

import pytest

import polyglot
from polyglot import protocol as wire

HERE = Path(__file__).resolve().parent
VECTORS = HERE.parent / "vectors"
SESSION = "01" * 16
USB = json.loads((VECTORS / "usb-v1.json").read_text())
MATCHER = json.loads((VECTORS / "matcher-v1.json").read_text())


@pytest.fixture(scope="module")
def binaries(tmp_path_factory):
    print(polyglot.__file__)
    target = tmp_path_factory.mktemp("native-storage")
    for name in ("bridge", "faults"):
        subprocess.run([HERE / "build.sh", target / name, name], check=True, timeout=90)
    return target


class Pipe:
    def __init__(self, process):
        self.process = process
        self.req = 0

    def raw(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()
        return json.loads(self.process.stdout.readline())

    def call(self, op, **fields):
        self.req += 1
        reply = self.raw(wire.encode_request(op, self.req, SESSION, **fields))
        return wire.validate_reply(op, reply, req=self.req, session=SESSION)


@contextlib.contextmanager
def connection(binary, image, *flags):
    with subprocess.Popen([binary, image, *flags], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
        try:
            yield Pipe(p)
        finally:
            p.stdin.close()
            assert p.wait(timeout=5) == 0


def upload(pipe, blob, sha=None, slot=33):
    begin = pipe.call("matcher_begin", slot=slot, length=len(blob), sha256=sha or hashlib.sha256(blob).hexdigest())
    assert begin["ok"]
    for offset in range(0, len(blob), 176):
        chunk = blob[offset:offset + 176]
        frame = pipe.call("matcher_frame", upload=begin["upload"], offset=offset, data=chunk.hex())
        assert frame["next"] == offset + len(chunk)
    return pipe.call("matcher_commit", upload=begin["upload"])


def test_power_loss_and_capacity(binaries):
    subprocess.run([binaries / "faults"], check=True, timeout=20)


def test_vectors_and_reboot(binaries, tmp_path):
    binary, image = binaries / "bridge", tmp_path / "flash"
    with connection(binary, image) as p:
        hello = p.call("hello")
        assert hello["store_state"] == "unprovisioned" and not hello["execution_enabled"]
        assert p.call("action_run", action=240)["error"] == "store_error"
    with connection(binary, image, "--provision") as p:
        for request in USB["valid"]:
            reply = p.raw((wire.dumps(request) + "\n").encode())
            wire.validate_reply(request["op"], reply, req=request["req"], session=SESSION)
            assert reply["ok"], reply
        p.req = 7
        assert p.call("list")["experiment"] is None
        assert p.call("rule_put", rule=[1, 1, 1, 2, 241, 1])["error"] == "in_use"
        assert p.call("code_put", slot=2, code=USB["valid"][1]["code"])["error"] == "in_use"
        assert p.call("code_put", slot=1, code={"proto":"SONY","bits":12,"value":"0xA91"})["error"] == "in_use"
        blob = bytes.fromhex(MATCHER["hex"])
        assert upload(p, blob)["sha256"] == MATCHER["sha256"]
        assert upload(p, blob, sha="00"*32)["error"] == "bad_checksum"
        assert upload(p, blob + b"\0")["error"] == "bad_matcher"
        assert upload(p, blob[:-1]+blob[59:60])["error"] == "bad_matcher"
        assert p.call("rule_put", rule=[1, 2, 33, 2, 241, 1])["ok"]
        assert p.call("matcher_begin",slot=33,length=len(blob),sha256=MATCHER["sha256"])["error"] == "in_use"
        before = p.call("list")
    # No Python server or running USB process participates in this match.
    data = json.loads((VECTORS / "frame-v1.json").read_text())
    raw = next(row["raw"]["timings"] for row in data["cases"] if row["name"] == "good")
    matched = subprocess.run([binary, image, "--observe"],input=" ".join(map(str,raw)),
                             capture_output=True,text=True,check=True,timeout=5)
    assert matched.stdout == "2 241\n"
    with connection(binary, image) as p:
        h = p.call("hello")
        assert h["boot"] != before["boot"]
        current = p.call("list")
        for key in ("codes","matchers","rules","generation"):
            assert current[key] == before[key]
        assert int(p.call("action_run",action=241)["request_id"][-8:],16) == 65
        assert p.call("rule_del",id=1)["ok"]
        assert p.call("rules_clear")["rules"] == []
        assert p.call("list")["matchers"] == before["matchers"]


def test_usb_is_bounded_and_strict(binaries, tmp_path):
    with connection(binaries/"bridge", tmp_path/"flash","--provision","--one-node") as p:
        for bad in (b'{', b'[]', b'debug', b'{}{}', b'{"req":1,"req":2}',
                    b'{"a":1.0}', b'{"a":{"dup":1,"dup":2}}', b'{"s":"\xff"}', b'{}\x00',
                    b'{"s":"\\u0073"}', b'[[[[[[[[[]]]]]]]]]'):
            assert p.raw(bad+b'\n') == {"ev":"error","error":"bad_json"}
        assert p.raw(b"x"*513+b'{"op":"action_run"}\n')["error"] == "line_too_long"
        hello = wire.dumps({"op":"hello","req":1,"session":SESSION}).encode()
        assert p.raw(hello.ljust(512)+b"\r\n")["build"] == "one-node"
        p.req = 1
        assert p.raw(hello+b"\n")["error"] == "bad_request"
        for bad in USB["invalid"]:
            bad = dict(bad)
            if type(bad["req"]) is int and bad["req"] > 0:
                p.req += 1
                bad["req"] = p.req
            assert not p.raw((wire.dumps(bad)+"\n").encode()).get("ok")
        # Semantically invalid but identifiable requests yield only one reply.
        for code in ({"proto":"SONY","bits":32,"value":"0x12345678"},
                     {"proto":"SONY","bits":15,"value":"0x8000"},
                     {"proto":"SONY","bits":12,"value":"0xa90"},
                     {"proto":"NEC","bits":32,"value":"0x00000000","extra":1}):
            p.req += 1
            m = dict(op="code_put",req=p.req,session=SESSION,code=code,slot=1)
            r = p.raw((wire.dumps(m)+"\n").encode())
            assert r["req"] == p.req and r["error"] == "bad_code"
        assert p.call("rule_put",rule=[1,1,1,2,240,1])["error"] == "bad_rule"
        assert p.call("rule_put",rule=[1,1,1,1,240,1])["error"] == "missing_trigger"
        assert not p.call("list")["rules"]


def test_staged_upload_and_fences(binaries,tmp_path):
    with connection(binaries/"bridge", tmp_path/"flash","--provision") as p:
        assert p.call("hello")["ok"]
        def begin():
            return p.call("matcher_begin",slot=33,length=5,sha256="00"*32)["upload"]
        first = begin()
        exp = "55"*16
        assert p.call("experiment_start",experiment=exp)["error"] == "busy"
        assert p.call("matcher_frame",upload=first,offset=1,data="00")["error"] == "bad_offset"
        assert p.call("matcher_frame",upload=first,offset=0,data="00")["error"] == "bad_request"
        second = begin()
        assert p.call("matcher_commit",upload=second)["error"] == "bad_length"
        table = (b"PGM\x01\x01" + struct.pack(">8I",500,620,500,620,1550,1750,5000,40000) +
                 struct.pack(">HB4I",400,2,0,0,0,0) + bytes([16]) +
                 b"".join(struct.pack(">h",t)+t.to_bytes(50,"big") for t in range(16)))
        assert upload(p,table)["sha256"] == hashlib.sha256(table).hexdigest()
        third = begin()
        assert p.call("rules_clear")["ok"]
        assert p.call("matcher_commit",upload=third)["error"] == "bad_request"
        assert p.call("experiment_start",experiment=exp)["receiver_idle"]
        assert p.call("action_run",action=241)["error"] == "busy"
        assert p.call("rules_clear")["error"] == "busy"
        assert p.call("list")["experiment"] == exp
        assert p.call("experiment_stop",experiment="33"*16)["error"] == "bad_request"
        assert not p.call("experiment_stop",experiment=exp)["capture_loss"]


def test_full_list_and_offline_exact_matcher_overlap(binaries,tmp_path):
    image, binary = tmp_path/"flash", binaries/"bridge"
    code = 0x20DF40BF
    packed = (b"PGM\x01\x01" + struct.pack(">8I",500,620,500,620,1550,1750,5000,40000) +
              struct.pack(">HB4I",32,3,8900,9100,4400,4600) +
              struct.pack(">BhI",1,18,code))
    with connection(binary,image,"--provision") as p:
        assert p.call("hello")["ok"]
        for slot in range(1,33):
            value = ({"proto":"NEC","bits":32,"value":f"0x{code:08X}"} if slot == 1 else
                     {"proto":"PANASONIC","bits":48,"value":f"0x{slot:012X}"})
            assert p.call("code_put",slot=slot,code=value)["ok"]
        for slot in range(33,37):
            assert upload(p,packed,slot=slot)["ok"]
        for rid in range(1,33):
            trigger = 33 if rid == 2 else 1
            assert p.call("rule_put",rule=[1,rid,trigger,2,240 if rid == 1 else 241,1])["ok"]
        snap = p.call("list")
        assert (len(snap["codes"]),len(snap["matchers"]),len(snap["rules"])) == (32,4,32)
    timings = [9000,4500]
    for bit in f"{code:032b}":
        timings.extend((560,1690 if bit == "1" else 560))
    def observe(raw):
        return subprocess.run([binary,image,"--observe"],input=" ".join(map(str,raw)),
                              text=True,capture_output=True,check=True,timeout=5).stdout.strip()
    assert observe(timings+[560]) == "1 240"
    # With the first exact rule deleted, the simultaneously matching temperature
    # rule has the lowest ID. Both evaluations read only the persisted snapshot.
    with connection(binary,image) as p:
        assert p.call("hello")["ok"] and p.call("rule_del",id=1)["ok"]
    assert observe(timings+[560]) == "2 241"
    assert observe(timings+[560,1000,560]) == "0 0"


@pytest.mark.parametrize("first_removal", ["rule_del", "rules_clear"])
def test_full_active_removal(binaries, tmp_path, first_removal):
    image, binary = tmp_path / "flash", binaries / "bridge"
    with connection(binary, image, "--provision") as p:
        assert p.call("hello")["generation"] == 1
        assert p.call("code_put", slot=1, code=USB["valid"][1]["code"])["ok"]
        assert upload(p, bytes.fromhex(MATCHER["hex"]))["ok"]
        for rid in (1, 2, 3):
            assert p.call("rule_put", rule=[1, rid, 1 if rid == 1 else 33, 2, 240, 1])["ok"]
        # Exercise the legacy journal layout through production USB writes.
        for generation in range(7, 513):
            code = {"proto": "SONY", "bits": 12, "value": f"0x{generation:03X}"}
            assert p.call("code_put", slot=2, code=code)["ok"]
        before = p.call("list")
        assert before["generation"] == 512 and len(before["rules"]) == 3
        assert p.call("rule_put", rule=[1, 4, 1, 2, 241, 1])["error"] == "full"
    with connection(binary, image) as p:
        assert p.call("hello")["generation"] == 512
        fields = {"id": 2} if first_removal == "rule_del" else {}
        assert p.call(first_removal, **fields)["ok"]
        changed = p.call("list")
        assert changed["generation"] == 513
        expected = [r for r in before["rules"] if first_removal == "rule_del" and r[1] != 2]
        assert changed["rules"] == expected
        assert p.call(first_removal, **fields)["ok"]
        assert p.call("list")["generation"] == 513
        assert p.call("rules_clear")["rules"] == []
    with connection(binary, image) as p:
        assert p.call("hello")["store_state"] == "ok"
        after = p.call("list")
        assert after["generation"] == (514 if first_removal == "rule_del" else 513)
        assert not after["rules"]
        assert (after["codes"], after["matchers"]) == (before["codes"], before["matchers"])
        assert p.call("rule_put", rule=[1, 2, 33, 2, 240, 1])["error"] == "full"
    cases = json.loads((VECTORS / "frame-v1.json").read_text())["cases"]
    timings = next(c["raw"]["timings"] for c in cases if c["name"] == "good")
    result = subprocess.run([binary, image, "--observe"], input=" ".join(map(str, timings)),
                            capture_output=True, text=True, check=True, timeout=5)
    assert result.stdout == "0 0\n"
