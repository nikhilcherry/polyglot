"""Drive the firmware's C++ state machine over three independent loopback UDP sockets."""

import ctypes as c
import json
import socket
import subprocess
from contextlib import ExitStack
from pathlib import Path

import pytest

NODE = Path(__file__).resolve().parents[2] / "firmware/node"
HERE = Path(__file__).resolve().parent
LOCAL = "127.0.0.1"
PENDING, CONFIRMED, UNCONFIRMED = range(3)
REQUEST = (1 << 32) + 71


@pytest.fixture(scope="session")
def library(tmp_path_factory):
    so = tmp_path_factory.mktemp("wiz") / "libtest_wiz.so"
    subprocess.run([
        "g++", "-std=c++17", "-fPIC", "-shared", "-Wall", "-Wextra", "-Werror",
        "-I", NODE / "src", "-I", NODE / "include", HERE / "driver.cpp",
        NODE / "src/polyglot/wiz.cpp", "-o", so,
    ], check=True)
    dll = c.CDLL(str(so))
    dll.wiz_new.argtypes = []
    dll.wiz_new.restype = c.c_void_p
    dll.wiz_delete.argtypes = [c.c_void_p]
    dll.wiz_delete.restype = None
    dll.wiz_stop.argtypes = [c.c_void_p, c.c_uint64]
    dll.wiz_stop.restype = None
    dll.wiz_poll.argtypes = [c.c_void_p, c.c_uint64, c.c_uint32]
    dll.wiz_poll.restype = c.c_int
    dll.wiz_start.argtypes = [c.c_void_p, c.c_uint64, c.c_bool, c.c_uint32,
                              c.POINTER(c.c_uint16), c.c_size_t]
    dll.wiz_start.restype = c.c_bool
    return dll


def bulb_socket(stack):
    sock = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
    # Avoid collisions with the DUT's three fixed return-port ranges.
    for port in range(12000, 16384):
        try:
            sock.bind((LOCAL, port))
            sock.setblocking(False)
            return sock
        except OSError:
            continue
    raise AssertionError("No local test ports")


class Bulb:
    def __init__(self, stack, index):
        self.sock = bulb_socket(stack)
        self.mac = f"0200000000{index + 1:02x}"
        self.echo = True
        self.state = False
        self.writes = []
        self.reads = []
        self.responses = []
        self.fault = None

    def pump(self):
        try:
            data, address = self.sock.recvfrom(2048)
        except BlockingIOError:
            return
        assert address[0] == LOCAL
        msg = json.loads(data)
        assert set(msg) == {"id", "method", "params"}
        method = msg["method"]
        if method == "getPilot":
            assert msg["params"] == {}
            self.reads.append(address)
            result = {"mac": self.mac, "state": self.state, "rssi": -53,
                      "sceneId": 0, "dimming": 77, "src": ""}
        else:
            assert method == "setPilot"
            assert set(msg["params"]) == {"state"}
            assert type(msg["params"]["state"]) is bool
            self.state = msg["params"]["state"]
            self.writes.append(address)
            result = {"success": True}
        reply = {"method": method, "env": "pro", "result": result}
        if self.echo:
            reply["id"] = msg["id"]
        self.responses.append((address, reply))
        if self.fault is None or not self.fault(self, address, reply):
            self.send(reply, address)

    def send(self, reply, address):
        wire = reply if isinstance(reply, bytes) else json.dumps(reply).encode()
        assert address[0] == LOCAL
        self.sock.sendto(wire, address)


class Run:
    def __init__(self, dll, stack):
        self.dll = dll
        self.ptr = dll.wiz_new()
        stack.callback(lambda: dll.wiz_delete(self.ptr))
        self.bulbs = [Bulb(stack, n) for n in range(3)]
        self.now = 0
        self.id = REQUEST

    def restart(self):
        self.dll.wiz_delete(self.ptr)
        self.ptr = self.dll.wiz_new()

    def start(self, state=True, count=3):
        ports = (c.c_uint16 * 3)(*[b.sock.getsockname()[1] for b in self.bulbs])
        return self.dll.wiz_start(self.ptr, self.id, state, self.now, ports, count)

    def tick(self, id_=None):
        result = self.dll.wiz_poll(self.ptr, self.id if id_ is None else id_, self.now)
        for bulb in self.bulbs:
            bulb.pump()
        self.now += 1
        return result

    def finish(self):
        for _ in range(2005):
            result = self.tick()
            if result != PENDING:
                return result
        raise AssertionError("No terminal result")

    def stop(self):
        self.dll.wiz_stop(self.ptr, self.id)


@pytest.fixture
def run(library):
    with ExitStack() as stack:
        yield Run(library, stack)


@pytest.mark.parametrize("echo", [True, False])
def test_three_fresh_readbacks_both_directions(run, echo):
    for bulb in run.bulbs:
        bulb.echo = echo
    for state in (True, False):
        assert run.start(state)
        assert run.finish() == CONFIRMED
        for bulb in run.bulbs:
            assert bulb.state is state
            assert len({bulb.reads[-2], bulb.writes[-1], bulb.reads[-1]}) == 3
        run.stop()
        run.id += 1
    assert all(len(b.writes) == 2 and len(b.reads) == 4 for b in run.bulbs)


def test_empty_busy_id_bound_and_cancel(run):
    assert not run.start(count=0)
    assert not run.start(count=4)
    assert run.start()
    run.tick()
    assert not run.start()
    assert run.tick(run.id + 1) == UNCONFIRMED
    run.dll.wiz_stop(run.ptr, run.id + 1)
    assert not run.start()
    run.stop()
    assert run.tick() == UNCONFIRMED
    run.now += 2100
    assert run.tick() == UNCONFIRMED
    assert not any(b.writes for b in run.bulbs)


@pytest.mark.parametrize("fault", ["missing", "unlisted", "wrong-method", "wrong-id"])
def test_validate_entire_group_before_any_set(run, fault):
    def inject(bulb, addr, reply):
        if fault == "missing":
            return True
        if fault == "unlisted":
            reply["result"]["mac"] = "020000000099"
        elif fault == "wrong-method":
            reply["method"] = "setPilot"
        else:
            reply["id"] += 1
    run.bulbs[-1].fault = inject
    assert run.start()
    assert run.finish() == UNCONFIRMED
    assert not any(b.writes for b in run.bulbs)
    assert len(run.bulbs[-1].reads) == 3


@pytest.mark.parametrize("fault", ["missing", "wrong-id", "omitted-id", "wrong-method",
                                   "other-mac", "integer-state", "discovery-socket", "other-port",
                                   "duplicate-state", "oversize", "stale-state", "trailing"])
def test_fresh_verify_requires_exact_fields_and_peer(run, fault):
    def inject(bulb, addr, reply):
        if reply["method"] != "getPilot" or not bulb.writes:
            return
        if fault == "missing":
            return True
        if fault == "wrong-id":
            reply["id"] += 1
        elif fault == "omitted-id":
            del reply["id"]
        elif fault == "wrong-method":
            reply["method"] = "setPilot"
        elif fault == "other-mac":
            reply["result"]["mac"] = run.bulbs[0].mac
        elif fault == "integer-state":
            reply["result"]["state"] = 1
        elif fault == "discovery-socket":
            bulb.send(reply, bulb.reads[0])
            return True
        elif fault == "other-port":
            run.bulbs[0].send(reply, addr)
            return True
        elif fault == "duplicate-state":
            wire = json.dumps(reply).replace('"state": true', '"state": false,"state": true')
            bulb.send(wire.encode(), addr)
            return True
        elif fault == "oversize":
            bulb.send(json.dumps(reply).encode() + b' ' * 1000, addr)
            return True
        elif fault == "trailing":
            bulb.send(json.dumps(reply).encode() + b'x', addr)
            return True
        elif fault == "stale-state":
            reply["result"]["state"] = False
    run.bulbs[-1].fault = inject
    assert run.start()
    assert run.finish() == UNCONFIRMED
    assert all(len(b.writes) == 1 for b in run.bulbs)


@pytest.mark.parametrize("rejection", ["false", "unsigned", "missing"])
def test_set_rejection_even_when_already_on(run, rejection):
    def inject(bulb, addr, reply):
        if reply["method"] != "setPilot":
            return
        if rejection == "false":
            reply["result"]["success"] = False
        elif rejection == "unsigned":
            error = dict(reply)
            del error["result"]
            error["error"] = {"code": -32602, "message": "invalid params"}
            bulb.send(error, addr)  # A subsequent positive ack must not erase a rejection.
        else:
            return True
    for bulb in run.bulbs:
        bulb.state = True
    run.bulbs[-1].fault = inject
    assert run.start()
    assert run.finish() == UNCONFIRMED
    assert all(len(b.writes) == 1 for b in run.bulbs)
    assert all(len(b.reads) == 1 for b in run.bulbs)


def test_delays_duplicates_bounded_get_retries_and_clock_wrap(run):
    run.now = (1 << 32) - 10

    def inject(bulb, addr, reply):
        if reply["method"] == "getPilot" and bulb.reads.count(addr) == 1:
            return True
        bulb.send(reply, addr)  # duplicate
    run.bulbs[0].fault = inject
    assert run.start()
    assert run.finish() == CONFIRMED
    assert len(run.bulbs[0].reads) == 4
    assert all(len(b.writes) == 1 for b in run.bulbs)


def test_no_id_restart_drops_old_verify_and_never_replays_set(run):
    bulb = run.bulbs[-1]
    bulb.echo = False

    def drop_verification(b, addr, reply):
        return b.writes and reply["method"] == "getPilot"
    bulb.fault = drop_verification
    assert run.start()
    assert run.finish() == UNCONFIRMED
    old_addr, old_reply = bulb.responses[-1]
    run.restart()
    assert run.tick() == UNCONFIRMED
    assert len(bulb.writes) == 1
    run.id += 1
    bulb.writes.clear()

    def replay(b, addr, reply):
        if b.writes and reply["method"] == "getPilot":
            assert old_addr != addr
            b.send(old_reply, old_addr)
            return True
    bulb.fault = replay
    assert run.start()
    assert run.finish() == UNCONFIRMED
    assert len(bulb.writes) == 1


def test_no_id_refused_before_set_after_port_wrap(run):
    run.id = (1 << 32) + 16384
    for bulb in run.bulbs:
        bulb.echo = False
    assert run.start()
    assert run.finish() == CONFIRMED
    run.restart()
    run.id += 1
    assert run.start()
    assert run.finish() == UNCONFIRMED
    assert all(len(b.writes) == 1 for b in run.bulbs)
    run.stop()
    run.id += 1
    for bulb in run.bulbs:
        bulb.echo = True
    assert run.start()
    assert run.finish() == CONFIRMED


def test_deadline_precedes_any_late_work(run):
    assert run.start()
    run.now += 2000
    assert run.finish() == UNCONFIRMED
    assert not any(b.reads or b.writes for b in run.bulbs)
    run.stop()
    run.now += 100_000
    assert run.tick() == UNCONFIRMED


def test_wifi_reconnect_between_polls_invalidates_old_transaction(library):
    library.wiz_disconnect_latched.argtypes = []
    library.wiz_disconnect_latched.restype = c.c_bool
    assert library.wiz_disconnect_latched()


def test_cancel_after_partial_write_runs_no_remaining_sets(run):
    assert run.start()
    while not run.bulbs[0].writes:
        assert run.tick() == PENDING
    run.stop()
    for _ in range(10):
        assert run.tick() == UNCONFIRMED
    assert [len(b.writes) for b in run.bulbs] == [1, 0, 0]
    run.restart()
    assert run.tick() == UNCONFIRMED
    assert [len(b.writes) for b in run.bulbs] == [1, 0, 0]


def test_completed_id_cannot_restart_or_reuse_return_ports(run):
    assert run.start()
    assert run.finish() == CONFIRMED
    run.stop()
    assert not run.start()
    run.id -= 1
    assert not run.start()
    assert all(len(b.writes) == 1 for b in run.bulbs)
