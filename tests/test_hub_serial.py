"""Exercise the reader thread and host correlation with a memory-only serial double."""
import asyncio
from collections import deque
import threading

import pytest

from polyglot import protocol as P
from polyglot.hub import HubError, SerialHub, SimHub

CODE = {"proto": "SONY", "bits": 12, "value": "0xA90"}


class MemorySerial:
    """Blocking byte stream, with short reads, pyserial-style timeouts and no OS I/O."""

    def __init__(self, node):
        self.node = node
        self.incoming = bytearray()
        self.cv = threading.Condition()
        self.read_threads = set()
        self.closed = False
        self.commands = []
        self.respond = None

    def put(self, message):
        data = message if isinstance(message, bytes) else (P.dumps(message) + "\n").encode()
        with self.cv:
            self.incoming.extend(data)
            self.cv.notify_all()

    @property
    def in_waiting(self):
        with self.cv:
            return len(self.incoming)

    def read(self, n):
        self.read_threads.add(threading.current_thread().ident)
        with self.cv:
            self.cv.wait_for(lambda: self.closed or self.incoming, timeout=0.02)
            if self.closed:
                raise OSError("fake disconnect")
            count = min(37, n)
            data = bytes(self.incoming[:count])
            del self.incoming[:count]
            return data

    def write(self, line):
        m = P.loads_strict(line)
        self.commands.append(m)
        replies = self.node.handle_line(line[:-1])
        if self.respond:
            return self.respond(m, replies, line)
        for reply in replies:
            self.put(reply)
        return len(line)

    def close(self):
        with self.cv:
            self.closed = True
            self.cv.notify_all()


def test_fake_serial_stale_sessions_outstanding_commands_and_short_write():
    async def run():
        node = SimHub().node
        first, second = MemorySerial(node), MemorySerial(node)
        ports = deque([first, second])
        def factory(name, baud, **options):
            assert name == "memory-only" and baud == 115200
            assert options["timeout"] > 0 and options["write_timeout"] > 0
            return ports.popleft()

        h = SerialHub("memory-only", serial_factory=factory, timeout_scale=0.02)
        errors = []

        async def consume(ev):
            errors.append(ev)
        h.on_event = consume
        await h.start()
        old_session = h.session
        old_reply = None

        def take_down(m, replies, line):
            nonlocal old_reply
            old_reply = replies[0]
            first.close()  # write completed; final reply lost on disconnect
            return len(line)

        first.respond = take_down
        results = await asyncio.gather(h.request("code_put", slot=1, code=CODE),
                                       h.request("rules_clear"), return_exceptions=True)
        assert all(isinstance(r, HubError) and r.code == "disconnected" for r in results)
        assert first.commands[-1]["op"] == "code_put"

        def reconnect(m, replies, line):
            # Borrow the exact new req, use the old session and an ok:true write.
            second.put({**old_reply, "req": m["req"], "session": old_session})
            for r in replies:
                second.put(r)
            return len(line)

        second.respond = reconnect
        await h.start()
        assert h.session != old_session and h.stale_replies == 2
        assert h.initial["codes"] == [{"slot": 1, "code": CODE}]
        assert any(e.get("error") == "disconnected" for e in errors)
        assert threading.current_thread().ident not in (first.read_threads | second.read_threads)
        assert len(first.read_threads) == len(second.read_threads) == 1

        second.respond = lambda m, replies, line: len(line) - 1
        with pytest.raises(HubError) as e:
            await h.request("rules_clear")
        assert e.value.code == "disconnected" and e.value.unknown
        await h.stop()
        assert second.closed
    asyncio.run(run())


def test_invalid_echo_freezes_writes_until_readback_and_delivery_is_bounded():
    async def run():
        stream = MemorySerial(SimHub().node)
        hub = SerialHub("memory-only", serial_factory=lambda *a, **k: stream,
                        max_events=3, max_inbox=4, timeout_scale=0.1)
        gate = asyncio.Event()
        entered = asyncio.Event()
        events = []

        async def consume(ev):
            events.append(ev)
            entered.set()
            await gate.wait()
        hub.on_event = consume
        await hub.start()

        def wrong_value(m, replies, line):
            for r in replies:
                stream.put({**r, "slot": 2})
            return len(line)

        stream.respond = wrong_value
        with pytest.raises(HubError) as bad:
            await hub.request("code_put", slot=1, code=CODE)
        assert bad.value.code == "unknown_result" and bad.value.unknown
        with pytest.raises(HubError) as blocked:
            await hub.request("rules_clear")
        assert blocked.value.code == "unknown_result"

        stream.respond = None
        for _ in range(80):
            stream.put({"ev": "error", "error": "bad_code"})
        await asyncio.wait_for(entered.wait(), 1)
        fence = await hub.request("list")  # independent of stalled consumer
        assert fence["codes"] == [{"slot": 1, "code": CODE}]
        assert hub.events_dropped and len(hub._events) <= hub.max_events + 1
        gate.set()
        await hub.wait_consumed(fence.event_cursor, timeout=1)
        assert any(e.get("error") == "capture_loss" for e in events)
        await hub.stop()
    asyncio.run(run())
