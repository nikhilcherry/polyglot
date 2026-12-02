"""Hub transports for the finale (docs/CONTRACTS.md "Serial session and fences", "Integration points").

    Hub.start(), Hub.stop(), Hub.request(op, **fields)  - coroutines
    Hub.on_event                                         - ONE awaitable callback; events in wire order
    Hub.wait_consumed(cursor)                            - wait until the callback finished events < cursor

`SerialHub` is the real USB transport: a pyserial reader thread with a bounded hand-off to the event loop,
no `add_reader` (works on Linux and Windows). `SimHub` (simhub.py) is the same machinery over a simulated
node, so simulator and hardware share request correlation, strict parsing and fault handling.

Rules enforced here for every transport:
* one command outstanding, FIFO; req ids are 1..2^31-1 and never reused within a connection;
* a reply resolves only the pending request with the same req AND session; stale/duplicate/foreign replies
  are counted and dropped; a reply that does not validate or echo the request never counts as success;
* replies are resolved immediately and are NOT queued behind slow event consumers; events go to a bounded
  queue consumed in order by one task. Overflow, a garbled line or a lost connection is reported to
  `on_event` as {"ev":"error","error":...,"host":true} so the server can invalidate the experiment;
* after a write times out its outcome is unknown: further writes are refused (`unknown_result`) until a
  read-only `list` succeeds; nothing is ever retried or replayed automatically;
* while an experiment runs the host can read status, take a fence or stop the experiment.
"""
from __future__ import annotations

import asyncio
import collections
import logging
import secrets
import threading
from typing import Any, Awaitable, Callable

from . import protocol as P
from .errors import HubError
from .rules import MatcherTable, parse_matcher  # noqa: F401  (re-export for callers)

log = logging.getLogger("polyglot.hub")
EventCB = Callable[[dict[str, Any]], Awaitable[None]]


class Reply(dict):
    """A validated success reply. `.event_cursor` = number of events that precede it in wire order."""

    event_cursor: int = 0


class Hub:
    simulated: bool = False
    SOURCE = "HARDWARE"

    def __init__(self, *, timeout_scale: float = 1.0, max_events: int = 1024, max_inbox: int = 2048) -> None:
        self.on_event: EventCB | None = None
        self.timeout_scale = timeout_scale
        self.max_events, self.max_inbox = max_events, max_inbox
        self.connected = False
        self._ready = False
        self._lifecycle = asyncio.Lock()
        self._closing: asyncio.Task | None = None
        self.hello: dict[str, Any] | None = None
        self.initial: Reply | None = None  # the `list` taken right after hello on every connection
        self.rule_storage: dict[str, Any] | None = None
        self.session: str | None = None
        self.experiment: str | None = None
        self.uncertain = False
        self.connection_id = 0
        # counters (visible to tests and to /api/state diagnostics)
        self.stale_replies = 0
        self.debug_lines = 0
        self.events_dropped = 0
        self.consumer_errors = 0
        self._loop: asyncio.AbstractEventLoop | None = None
        self._cmd_lock: asyncio.Lock | None = None
        self._pending: tuple[int, str, dict[str, Any], asyncio.Future[Reply]] | None = None
        self._next_req = 1
        self._uploads: dict[str, tuple[int, str]] = {}
        self._inbox: collections.deque[tuple[str, Any]] = collections.deque()
        self._inbox_lock = threading.Lock()
        self._drain_scheduled = False
        self._overflow = False
        self._events: collections.deque[dict[str, Any]] = collections.deque()
        self._ev_cv: asyncio.Condition | None = None
        self._enqueued = 0
        self._consumed = 0
        self._consumer_failure: int | None = None
        self._consumer: asyncio.Task[None] | None = None
        self._splitter = P.LineSplitter(P.MAX_NODE_LINE_BYTES)

    # ----------------------------------------------------------------- transport hooks (subclasses)
    async def _open(self) -> None:
        raise NotImplementedError

    async def _write(self, line: bytes) -> None:
        raise NotImplementedError

    async def _close(self) -> None:
        raise NotImplementedError

    # ----------------------------------------------------------------- lifecycle
    async def start(self) -> None:
        """Open the transport, hello (8 s), then a read-only list so experiment/storage state is known."""
        async with self._lifecycle:
            if self._ready and self.connected:
                return
            if self._closing:
                await self._closing
                self._closing = None
            if self._consumer:
                await self._stop_session()
            await self._start_session()

    async def _start_session(self) -> None:
        self._loop = asyncio.get_running_loop()
        self._cmd_lock = asyncio.Lock()
        self._ev_cv = asyncio.Condition()
        self.session = secrets.token_hex(16)
        self.connection_id += 1
        self._next_req = 1
        self._pending = None
        self._uploads.clear()
        self.uncertain = False
        self.experiment = None
        self.hello = self.initial = None
        self.rule_storage = None
        self._splitter = P.LineSplitter(P.MAX_NODE_LINE_BYTES)
        self._events.clear()
        self._events_ready = asyncio.Event()
        with self._inbox_lock:
            self._inbox.clear()
            self._drain_scheduled = False
            self._overflow = False
        self._enqueued = self._consumed = 0
        self._consumer_failure = None
        self._consumer = asyncio.create_task(self._consume(), name="polyglot-hub-consumer")
        self.connected = True
        try:
            await self._open()
            async with self._cmd_lock:
                self.hello = await self._request_locked("hello", {})
                self.initial = await self._request_locked("list", {})
                self._ready = True
        except BaseException:
            await self._teardown("disconnected", emit=False)
            raise

    async def stop(self) -> None:
        async with self._lifecycle:
            if self._closing:
                await self._closing
                self._closing = None
            await self._stop_session()

    async def _stop_session(self) -> None:
        if self._loop is None:
            return
        if self._consumer is not None and asyncio.current_task() is not self._consumer:
            for _ in range(100):  # let already-queued events reach the server (best effort, 1 s)
                if self._consumed >= self._enqueued:
                    break
                await asyncio.sleep(0.01)
        await self._teardown("disconnected", emit=False)

    async def _teardown(self, reason: str, *, emit: bool) -> None:
        was = self.connected
        self.connected = self._ready = False
        self._fail_pending(HubError(reason, "connection closed", unknown=True))
        await self._notify()
        try:
            await self._close()
        except Exception:  # pragma: no cover - transport close must not mask the original failure
            log.exception("transport close failed")
        if emit and was:
            self._enqueue_event({"ev": "error", "error": reason, "host": True})
            await asyncio.sleep(0)
        if self._consumer is not None and not emit:
            c, self._consumer = self._consumer, None
            if c is not asyncio.current_task():
                c.cancel()
                # Absorb the consumer's cancellation while propagating cancellation
                # of the reconnect/stop task that is awaiting its teardown.
                await asyncio.gather(c, return_exceptions=True)

    def _transport_lost(self, reason: str = "disconnected") -> None:
        """Loop thread: the link is gone. Pending requests fail; the server is told via an error event."""
        if not self.connected:
            return
        self.connected = self._ready = False
        self._fail_pending(HubError(reason, "link lost", unknown=True))
        self._enqueue_event({"ev": "error", "error": reason, "host": True})
        self._closing = asyncio.create_task(self._close_quietly())

    async def _close_quietly(self) -> None:
        await self._notify()  # release cursor waiters even when the consumer is stalled
        try:
            await self._close()
        except Exception:  # pragma: no cover
            pass

    # ----------------------------------------------------------------- requests
    async def request(self, op: str, **fields: Any) -> Reply:
        if op not in P.REQUEST_FIELDS:
            raise HubError("unknown_op", op)
        if not self._ready or not self.connected or self._cmd_lock is None:
            raise HubError("disconnected")
        generation = self.connection_id
        async with self._cmd_lock:
            if not self.connected or not self._ready or generation != self.connection_id:
                raise HubError("disconnected")
            return await self._request_locked(op, fields)

    async def _request_locked(self, op: str, fields: dict[str, Any]) -> Reply:
        assert self._loop is not None and self.session is not None
        write = op in P.WRITE_OPS
        if op == "experiment_start" and self.hello and not self.hello["capture_capable"]:
            raise HubError("unavailable", "receiver cannot account for capture loss")
        if self.experiment and op not in P.EXPERIMENT_OPS:
            raise HubError("busy", "command unavailable during an experiment")
        if self.uncertain and write:
            raise HubError("unknown_result", "a previous write is unreconciled; list first")
        if self._next_req > P.MAX_REQ_ID:
            raise HubError("unavailable", "request ids exhausted; reconnect")
        req = self._next_req
        try:
            line = P.encode_request(op, req, self.session, **fields)
        except P.ProtocolError as e:
            raise HubError(e.code, e.detail) from None
        self._next_req += 1
        fut: asyncio.Future[Reply] = self._loop.create_future()
        self._pending = (req, op, dict(fields), fut)
        try:
            try:
                await self._write(line)
            except Exception as e:
                # A partial write may have reached the node: write outcome unknown, link suspect.
                self._transport_lost("disconnected")
                if fut.done() and not fut.cancelled():
                    fut.exception()
                raise HubError("disconnected", f"write failed: {type(e).__name__}", unknown=write) from None
            try:
                reply = await asyncio.wait_for(fut, P.request_timeout(op) * self.timeout_scale)
            except asyncio.TimeoutError:
                if write:
                    self.uncertain = True
                raise HubError("timeout", op, unknown=write) from None
        except asyncio.CancelledError:
            if write:
                self.uncertain = True
            raise
        except HubError as err:
            if write and err.unknown:
                self.uncertain = True
            raise
        finally:
            if self._pending is not None and self._pending[3] is fut:
                self._pending = None
        if not self.connected or reply["session"] != self.session:
            raise HubError("disconnected", unknown=write)
        self._after_success(op, fields, reply)
        return reply

    def _after_success(self, op: str, fields: dict[str, Any], reply: Reply) -> None:
        if op == "experiment_start":
            self.experiment = fields["experiment"]
        elif op == "experiment_stop":
            self.experiment = None
        elif op == "list":
            self.experiment = reply["experiment"]
            self.rule_storage = {
                "connection_id": self.connection_id,
                "store_state": reply["store_state"],
                "execution_enabled": reply["execution_enabled"],
            }
            self.uncertain = False  # a read-only fence reconciles; the server compares contents itself
        elif op == "matcher_begin":
            self._uploads[reply["upload"]] = (fields["slot"], fields["sha256"])
        elif op == "matcher_commit":
            self._uploads.pop(fields["upload"], None)

    def _fail_pending(self, err: HubError) -> None:
        if self._pending is not None:
            fut = self._pending[3]
            if not fut.done():
                fut.set_exception(err)
        self._pending = None

    def _resolve_reply(self, m: dict[str, Any]) -> None:
        p = self._pending
        if p is None or m.get("req") != p[0] or m.get("session") != self.session or p[3].done():
            self.stale_replies += 1  # late, duplicate, foreign-session or unsolicited: never resolves anything
            return
        req, op, fields, fut = p
        write = op in P.WRITE_OPS
        try:
            m = P.validate_reply(op, m, req=req, session=self.session)
        except P.ProtocolError as e:
            fut.set_exception(HubError("unknown_result" if write else "bad_json", f"invalid reply: {e.detail}", unknown=write))
            return
        if not m["ok"]:
            fut.set_exception(HubError(m["error"], op))
            return
        try:
            P.check_reply_matches(op, fields, m)
            if op == "matcher_commit":
                begun = self._uploads.get(fields["upload"])
                if begun is None or m["slot"] != begun[0] or m["sha256"] != begun[1]:
                    raise P.ProtocolError("unknown_result", "commit does not match begin")
            if op == "experiment_start" and m["seq"] > P.U32:
                raise P.ProtocolError("unknown_result")
        except P.ProtocolError as e:
            fut.set_exception(HubError(e.code, e.detail, unknown=write))
            return
        r = Reply(m)
        r.event_cursor = self._enqueued  # every event before this reply on the wire is already queued
        fut.set_result(r)

    # ----------------------------------------------------------------- ingest (any thread)
    def _ingest(self, data: bytes) -> None:
        """Feed raw bytes from the transport. Thread-safe for ONE producer thread (or the loop thread)."""
        items: list[tuple[str, Any]] = []
        for kind, line in self._splitter.feed(data):
            if kind == "overlong":
                items.append(("event", {"ev": "error", "error": "line_too_long", "host": True}))
                continue
            if not line.startswith(b"{"):
                self.debug_lines += 1  # node debug text never starts with a JSON object
                continue
            try:
                m = P.loads_strict(line)
                if m.get("ev") == "reply":
                    items.append(("reply", m))
                else:
                    items.append(("event", P.validate_event(m)))
            except P.ProtocolError:
                items.append(("event", {"ev": "error", "error": "bad_json", "host": True}))
        if not items:
            return
        with self._inbox_lock:
            for kind, obj in items:
                if len(self._inbox) >= self.max_inbox:
                    if kind == "event":
                        self.events_dropped += 1
                        if not self._overflow:
                            self._inbox.append(("loss", {"ev": "error", "error": "capture_loss", "host": True}))
                            self._overflow = True
                        continue
                    pending = self._pending
                    # Reserve one extra slot for the only solicited reply.
                    if (pending is None or obj.get("session") != self.session or obj.get("req") != pending[0]
                            or any(k == "reply" and m.get("req") == pending[0] and m.get("session") == self.session
                                   for k, m in self._inbox)):
                        self.stale_replies += 1
                        continue
                self._inbox.append((kind, obj))
            need = not self._drain_scheduled
            self._drain_scheduled = True
        if need and self._loop is not None:
            try:
                self._loop.call_soon_threadsafe(self._drain)
            except RuntimeError:  # loop closed during shutdown
                pass

    def _drain(self) -> None:
        with self._inbox_lock:
            items = list(self._inbox)
            self._inbox.clear()
            self._overflow = False
            self._drain_scheduled = False
        if not self.connected:
            return
        for kind, obj in items:
            if kind == "reply":
                self._resolve_reply(obj)
            else:
                self._enqueue_event(obj, force=kind == "loss")

    # ----------------------------------------------------------------- ordered event consumption
    def _enqueue_event(self, ev: dict[str, Any], force: bool = False) -> None:
        if len(self._events) >= self.max_events and not force:
            self.events_dropped += 1
            if not self._loss_pending():
                self._enqueue_event({"ev": "error", "error": "capture_loss", "host": True}, force=True)
            return
        if force and self._loss_pending():
            return
        self._events.append(ev)
        self._enqueued += 1
        self._events_ready.set()

    def _loss_pending(self) -> bool:
        return bool(self._events) and self._events[-1].get("host") is True and self._events[-1].get("error") == "capture_loss"

    async def _notify(self) -> None:
        assert self._ev_cv is not None
        async with self._ev_cv:
            self._ev_cv.notify_all()

    async def _consume(self) -> None:
        assert self._ev_cv is not None
        cv = self._ev_cv
        while True:
            if not self._events:
                self._events_ready.clear()
                await self._events_ready.wait()
            ev = self._events.popleft()
            cb = self.on_event
            try:
                if cb is not None:
                    await cb(ev)
            except asyncio.CancelledError:
                raise
            except Exception:
                self.consumer_errors += 1
                if self._consumer_failure is None:
                    self._consumer_failure = self._consumed + 1
                log.exception("on_event callback failed")
            async with cv:
                self._consumed += 1
                cv.notify_all()

    async def wait_consumed(self, cursor: int, timeout: float | None = None) -> None:
        """Wait until the on_event callback has finished every event before `cursor` (a Reply.event_cursor).

        Must not be awaited from inside on_event itself (it would wait for its own completion).
        """
        if self._consumer is not None and asyncio.current_task() is self._consumer:
            raise RuntimeError("wait_consumed() called from the event consumer would deadlock")
        cv = self._ev_cv
        assert cv is not None
        generation = self.connection_id

        async def wait() -> None:
            async with cv:
                await cv.wait_for(lambda: self._consumed >= cursor or not self.connected
                                  or self.connection_id != generation)

        try:
            await asyncio.wait_for(wait(), timeout)
        except asyncio.TimeoutError:
            raise HubError("timeout", "events not consumed") from None
        if self.connection_id != generation or self._consumed < cursor:
            raise HubError("disconnected", "connection ended before events were consumed")
        if self._consumer_failure is not None and self._consumer_failure <= cursor:
            raise HubError("capture_loss", "ordered event callback failed")

    @property
    def event_cursor(self) -> int:
        return self._enqueued

    # ----------------------------------------------------------------- conveniences
    async def upload_matcher(self, slot: int, payload: bytes) -> Reply:
        """matcher_begin + consecutive matcher_frame chunks + matcher_commit. Returns the commit reply.

        The node keeps the old matcher unless the commit succeeds with a verified read-back.
        """
        import hashlib
        sha = hashlib.sha256(payload).hexdigest()
        r = await self.request("matcher_begin", slot=slot, length=len(payload), sha256=sha)
        up = r["upload"]
        for off in range(0, len(payload), P.MAX_MATCHER_CHUNK):
            chunk = payload[off:off + P.MAX_MATCHER_CHUNK]
            await self.request("matcher_frame", upload=up, offset=off, data=chunk.hex())
        return await self.request("matcher_commit", upload=up)


# ======================================================================================= serial transport
class SerialHub(Hub):
    """Real Node A over USB serial (115200 baud, JSON lines). Tests inject `serial_factory` (no real port)."""

    def __init__(self, port: str, baud: int = 115200, *, serial_factory: Callable[..., Any] | None = None, **kw: Any) -> None:
        super().__init__(**kw)
        self.port, self.baud = port, baud
        self._factory = serial_factory
        self._ser: Any = None
        self._thread: threading.Thread | None = None
        self._stop_evt = threading.Event()
        self._wlock = threading.Lock()

    async def _open(self) -> None:
        def open_port():
            options = {"timeout": 0.05, "write_timeout": 1.0}
            if self._factory is not None:
                return self._factory(self.port, self.baud, **options)
            import serial

            # Opening the CP2102 can pulse the Heltec's reset line. Leave both
            # modem lines deasserted so the application boots normally.
            port = serial.Serial(port=None, baudrate=self.baud, **options)
            port.dtr = port.rts = False
            port.port = self.port
            port.open()
            return port

        self._stop_evt = threading.Event()
        self._ser = await asyncio.get_running_loop().run_in_executor(None, open_port)
        if self._factory is None:
            # A command sent during the ESP32 boot banner can be lost or truncated.
            await asyncio.sleep(1.5)
        self._thread = threading.Thread(target=self._reader, args=(self._ser, self._stop_evt),
                                        name="polyglot-serial-reader", daemon=True)
        self._thread.start()

    def _reader(self, ser: Any, stop: threading.Event) -> None:
        """Reader thread: blocking reads only; parsing and hand-off are bounded (see Hub._ingest)."""
        loop = self._loop
        try:
            while not stop.is_set():
                n = getattr(ser, "in_waiting", 0)
                data = ser.read(min(n, 4096) if n else 1)
                if data and not stop.is_set():
                    self._ingest(bytes(data))
        except Exception:
            if not stop.is_set() and loop is not None:
                try:
                    loop.call_soon_threadsafe(self._transport_lost, "disconnected")
                except RuntimeError:
                    pass

    def _write_sync(self, ser: Any, line: bytes) -> None:
        with self._wlock:
            if ser.write(line) != len(line):
                raise OSError("incomplete serial write")

    async def _write(self, line: bytes) -> None:
        ser = self._ser
        if ser is None:
            raise OSError("not open")
        await asyncio.get_running_loop().run_in_executor(None, self._write_sync, ser, line)

    async def _close(self) -> None:
        self._stop_evt.set()
        ser, self._ser = self._ser, None
        if ser is not None:
            try:
                await asyncio.get_running_loop().run_in_executor(None, ser.close)
            except Exception:
                pass
        t, self._thread = self._thread, None
        if t is not None and t is not threading.current_thread():
            await asyncio.get_running_loop().run_in_executor(None, t.join, 1.0)


def __getattr__(name: str) -> Any:  # lazy re-export; simhub imports this module
    if name in ("SimHub", "BUTTONS"):
        from . import simhub

        return getattr(simhub, name)
    raise AttributeError(name)
