"""Exercise the complete simulator via the host protocol. No hardware or network."""
import asyncio
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from unittest.mock import patch

import pytest

from polyglot import protocol as P
from polyglot.hub import HubError, SimHub
from polyglot.rules import encode_matcher
from polyglot.simnode import QUARANTINE_MS, SimClock
from polyglot.simremote import AC_PROFILE, Frame, SimCallButton

CODE = SimCallButton.CODE
RULE = [1, 1, 1, 2, 240, 1]
EXP = "ab" * 16


def scenario(test):
    """Inject a started simulated A, B and USB session into an asyncio test."""
    def wrapper():
        async def run():
            h = SimHub(clock=SimClock(manual=True), timeout_scale=0.008)
            events = []

            async def consume(event):
                events.append(event)

            h.on_event = consume
            await h.start()
            try:
                await test(h, events)
            finally:
                await h.stop()
        asyncio.run(run())
    wrapper.__name__ = test.__name__
    return wrapper


async def save_exact(h):
    await h.request("code_put", slot=1, code=CODE)
    await h.request("rule_put", rule=RULE)


async def error(code, pending):
    with pytest.raises(HubError) as raised:
        await pending
    assert raised.value.code == code
    return raised.value


@scenario
async def test_coolix_status_observes_external_frames_and_retains_last_valid_code(h, events):
    sample = Path(__file__).parent / "vectors" / "coolix-24c.inc"
    timings = [int(value) for value in sample.read_text().split(",")]
    await h.request("experiment_start", experiment=EXP)
    for frame, count, seen in [
        (h.ac.frame(22), 1, None),  # the synthetic temperature demo uses a different protocol
        (Frame(timings, None), 2, "0xB2BF40"),
        (Frame(timings[:-1], None), 3, "0xB2BF40"),
    ]:
        await h._hear([(frame, 0)])
        status = await h.request("ac_status")
        assert (status["seen"], status["captures"], status["last_count"]) == (seen, count, len(frame.timings))
    await h.request("experiment_stop", experiment=EXP)
    await h.stop()
    h.node.reboot()
    await h.start()
    status = await h.request("ac_status")
    assert (status["seen"], status["captures"], status["last_count"]) == (None, 0, 0)
    await h.request("experiment_start", experiment=EXP)
    h.faults.arm("capture_loss")
    await h._hear([(Frame(timings, None), 0)])
    assert (await h.request("ac_status"))["captures"] == 0
    await h._hear([(Frame(timings, None), 0)])  # retained but marked unreliable after loss
    status = await h.request("ac_status")
    assert (status["seen"], status["captures"], status["last_count"]) == (None, 1, 99)


@scenario
async def test_disconnected_node_runs_repeats_only_once(h, events):
    await save_exact(h)
    await h.stop()
    await h.press("call_button", repeats=3)
    assert h.node_b.actions_run == 0
    await h.settle()
    assert h.net.all_on() and h.node_b.actions_run == 1
    assert all(not bulb.log for bulb in h.net.unlisted.values())
    await h.start()
    assert h.initial["rules"] == [RULE]
    await h.press("call_button")
    await h.settle()
    assert h.node_b.actions_run == 2
    assert [e["stage"] for e in events if e["ev"] == "fire"] == ["heard", "sent", "delivered", "confirmed"]


@scenario
async def test_true_silence_at_first_edge_and_conflicting_continuation(h, events):
    await save_exact(h)
    await h.press("call_button")
    # A button press returns after 50 ms acquisition idle. A conflicting unknown frame
    # STARTS 699 ms after the previous last edge and ENDS after the pending deadline.
    h.clock.advance(649)
    await h.press("unknown_remote")
    await h.settle()
    assert not h.node.fire_log and h.net.all_off()
    h.clock.advance(649)
    await h.press("call_button")  # the ignored signal extended the same gate
    await h.settle()
    assert not h.node.fire_log
    h.clock.advance(650)
    await h.press("call_button")
    h.clock.advance(649)
    assert h.node.pending_decision and not h.node.fire_log
    h.clock.advance(1)
    await h.settle()
    assert h.node_b.actions_run == 1


@scenario
async def test_multipart_requires_whole_matching_rows_and_a_settled_press(h, events):
    rows = [(n, h.ac.bits(n)) for n in range(18, 24)]
    await h.upload_matcher(33, encode_matcher(AC_PROFILE, rows))
    await h.request("rule_put", rule=[1, 1, 33, 2, 240, 1])
    for button in ("ac_mode", "ac_fan", "ac_power_off"):
        await h.press(button)
        await h.settle()
        h.clock.advance(700)
    for temp in (24, 28, 17):
        await h.press_temperature(temp)
        await h.settle()
        h.clock.advance(700)
    assert not h.node.fire_log
    await h.press_temperature(22)
    await h.press_temperature(23)  # a different permitted row still conflicts
    await h.settle()
    assert not h.node.fire_log
    h.clock.advance(700)
    first_part = Frame(h.ac.timings([h.ac.bits(22)[0]]), None)
    await h._hear([(first_part, 0)])
    await h.press_temperature(22)  # the preceding fragment closed the shared gate
    await h.settle()
    assert not h.node.fire_log
    h.clock.advance(700)
    await h.press_temperature(22, repeats=2)
    await h.settle()
    assert [f["temperature"] for f in h.node.fire_log] == [22]


@scenario
async def test_exact_matcher_overlap_uses_lowest_rule_id(h, events):
    await save_exact(h)
    # One receiver decoding the same pulse-distance frame as a fixed protocol is
    # a test-only node injection. No such raw-code input exists on the host API.
    await h.upload_matcher(33, encode_matcher(AC_PROFILE, [(22, h.ac.bits(22))]))
    await h.request("rule_put", rule=[1, 2, 33, 2, 241, 1])
    await h._hear([(Frame(h.ac.frame(22).timings, CODE), 0)])
    await h.settle()
    assert h.node.fire_log[0]["matched"] == [1, 2]
    assert h.node_b.actions_run == 1 and h.net.all_on()


@scenario
async def test_experiment_captures_every_frame_loss_fences_and_suppresses_rules(h, events):
    await save_exact(h)
    first = await h.request("experiment_start", experiment=EXP)
    assert first["seq"] == 0
    await error("busy", h.request("action_run", action=240))
    await h.press("call_button", repeats=2)
    await h.press("unknown_remote")
    await h.press_temperature(22, truncated=True)
    await h.press_temperature(19, capture_loss=True)
    await h.press_temperature(23)
    fence = await h.request("list")
    await h.wait_consumed(fence.event_cursor)
    raw = [e for e in events if e["ev"] == "raw"]
    assert [e["seq"] for e in raw] == [1, 2, 3, 4, 5, 7]
    assert len({e["boot"] for e in raw}) == 1
    assert all(e["experiment"] == EXP for e in raw)
    assert raw[4]["overflow"] and raw[5]["capture_loss"]
    assert any(e["ev"] == "error" and e["error"] == "capture_loss" for e in events)
    assert fence["capture_loss"] and fence["seq"] == 7 and fence["receiver_idle"]
    assert (await h.request("experiment_stop", experiment=EXP))["seq"] == 7
    await h.press("call_button")  # inside silence window of the last experimental capture
    await h.settle()
    assert not h.node.fire_log and h.net.all_off()


@scenario
async def test_truncation_latches_loss_until_the_next_experiment(h, events):
    await h.request("experiment_start", experiment=EXP)
    await h.press_temperature(22, truncated=True)
    await h.press_temperature(23)
    fence = await h.request("list")
    stop = await h.request("experiment_stop", experiment=EXP)
    await h.wait_consumed(stop.event_cursor)
    raw = [(e["seq"], e["overflow"], e["capture_loss"]) for e in events if e["ev"] == "raw"]
    assert raw == [(1, True, True), (2, False, True)]
    assert any(e.get("error") == "capture_loss" for e in events)
    assert all(f["seq"] == 2 and f["capture_loss"] for f in (fence, stop))
    assert not (await h.request("experiment_start", experiment="cd" * 16))["capture_loss"]


@scenario
async def test_start_during_acquisition_refuses_the_partial_press(h, events):
    started, release = asyncio.Event(), asyncio.Event()
    sleep = h.clock.sleep_ms

    async def hold_capture(ms):
        started.set()
        await release.wait()
        await sleep(ms)

    with patch.object(h.clock, "sleep_ms", hold_capture):
        press = asyncio.create_task(h.press_temperature(22))
        try:
            await started.wait()
            assert not (await h.request("list"))["receiver_idle"]
            await error("busy", h.request("experiment_start", experiment=EXP))
        finally:
            release.set()
            await press
    assert (await h.request("list"))["experiment"] is None
    start = await h.request("experiment_start", experiment=EXP)
    assert start["receiver_idle"] and start["seq"] == 0
    await h.press_temperature(23)
    stop = await h.request("experiment_stop", experiment=EXP)
    await h.wait_consumed(stop.event_cursor)
    assert [e["seq"] for e in events if e["ev"] == "raw"] == [1]


@scenario
async def test_unknown_write_requires_fence_and_is_never_replayed(h, events):
    h.faults.arm("late_reply", op="code_put", delay_s=0.070)
    err = await error("timeout", h.request("code_put", slot=1, code=CODE))
    assert err.unknown
    await error("unknown_result", h.request("rule_put", rule=RULE))
    h.faults.arm("foreign_session_reply", op="list")
    h.faults.arm("duplicate_reply", op="list")
    readback = await h.request("list")
    assert readback["codes"] == [{"slot": 1, "code": CODE}]
    await asyncio.sleep(0.075)
    assert h.stale_replies == 3
    await h.request("rule_put", rule=RULE)
    sent = [P.loads_strict(b) for b in h.sent_lines]
    assert sum(m["op"] == "code_put" for m in sent) == 1
    assert len({m["req"] for m in sent}) == len(sent)


@scenario
async def test_disconnect_abandons_queued_and_outstanding_writes(h, events):
    old = h.session
    h.faults.arm("disconnect_after", op="code_put")
    first = asyncio.create_task(h.request("code_put", slot=1, code=CODE))
    queued = asyncio.create_task(h.request("rule_put", rule=RULE))
    assert (await error("disconnected", first)).unknown
    await error("disconnected", queued)
    await h.start()
    assert h.session != old and h.initial["rules"] == []
    assert h.initial["codes"] == [{"slot": 1, "code": CODE}]
    assert sum(P.loads_strict(x)["op"] == "rule_put" for x in h.sent_lines) == 0
    assert any(e.get("error") == "disconnected" for e in events)


@scenario
async def test_nested_event_callback_can_issue_read_only_fence(h, events):
    async def nested(ev):
        if ev["ev"] == "rx":
            events.append((await h.request("list"))["experiment"])
    h.on_event = nested
    await h.press("call_button")
    end = await h.request("list")
    await h.wait_consumed(end.event_cursor, timeout=1)
    assert events == [None]


@scenario
async def test_disconnect_wakes_cursor_waiter_even_while_callback_is_stalled(h, events):
    entered, release = asyncio.Event(), asyncio.Event()

    async def stalled(ev):
        entered.set()
        await release.wait()

    h.on_event = stalled
    try:
        await h.press("call_button")
        await asyncio.wait_for(entered.wait(), 1)
        fence = await h.request("list")
        waiter = asyncio.create_task(h.wait_consumed(fence.event_cursor, timeout=1))
        await asyncio.sleep(0)
        h.faults.arm("disconnect_after", op="list")
        await error("disconnected", h.request("list"))
        await error("disconnected", waiter)
    finally:
        release.set()


def test_cancelling_reconnect_during_failed_handshake_teardown():
    async def run():
        h = SimHub()
        entered, cleaning = asyncio.Event(), asyncio.Event()

        async def consume(_event):
            entered.set()
            try:
                await asyncio.Future()
            finally:
                cleaning.set()
                await asyncio.Future()

        async def fail_open():
            h._enqueue_event({"ev": "error", "error": "bad_json"})
            await entered.wait()
            raise OSError("connection lost during open")

        h.on_event = consume
        h._open = fail_open
        reconnect = asyncio.create_task(h.start())
        await asyncio.wait_for(cleaning.wait(), 1)
        reconnect.cancel()
        with pytest.raises(asyncio.CancelledError):
            await asyncio.wait_for(reconnect, 1)
        await h.stop()

    asyncio.run(run())


@scenario
async def test_upload_atomicity_reference_checks_and_reset(h, events):
    old = encode_matcher(AC_PROFILE, [(22, h.ac.bits(22))])
    new = encode_matcher(AC_PROFILE, [(23, h.ac.bits(23))])
    sha = hashlib.sha256(new).hexdigest()
    original = await h.upload_matcher(33, old)
    for kind in ("store_interrupt", "store_error", "store_full"):
        h.faults.arm(kind)
        await error("full" if kind == "store_full" else "store_error", h.upload_matcher(33, new))
        assert (await h.request("list"))["matchers"] == [{"slot": 33, "sha256": original["sha256"]}]
    for why in ("gap", "checksum", "expired"):
        begin = await h.request("matcher_begin", slot=33, length=len(new), sha256=sha)
        up = begin["upload"]
        if why == "gap":
            await error("bad_offset", h.request("matcher_frame", upload=up, offset=1, data=new.hex()))
        elif why == "checksum":
            await h.request("matcher_frame", upload=up, offset=0, data=old.hex())
            await error("bad_checksum", h.request("matcher_commit", upload=up))
        else:
            h.clock.advance(5001)
            await error("bad_request", h.request("matcher_commit", upload=up))
        assert h.storage.snap.matchers[33] == old
    await save_exact(h)
    rule = [1, 2, 33, 2, 240, 1]
    await h.request("rule_put", rule=rule)
    await error("in_use", h.request("code_put", slot=1, code={**CODE, "value": "0xA91"}))
    await error("in_use", h.upload_matcher(33, new))
    await error("in_use", h.request("rule_put", rule=[1, 2, 33, 2, 241, 1]))
    await h.request("rules_clear")
    readback = await h.request("list")
    assert readback["rules"] == []
    assert readback["codes"] and readback["matchers"]


@scenario
async def test_fresh_bulb_readback_under_loss_stale_reply_and_retries(h, events):
    async def action(on=True):
        events.clear()
        reply = await h.request("action_run", action=240 if on else 241)
        await h.settle()
        assert all(e["request_id"] == reply["request_id"] for e in events)
        return events[-1]["stage"]
    h.faults.arm("ack_lost", count=3)
    assert await action() == "confirmed" and h.node_b.actions_run == 1
    assert all(sum(cmd == "setPilot" for cmd, _ in b.log) == 1 for b in h.net.bulbs.values())
    bulb = list(h.net.bulbs.values())[-1]
    bulb.stale = True  # already on, so a stale "on" looks like the expected result
    assert await action() == "unknown"
    bulb.stale = False
    bulb.online = False
    assert await action(False) == "unknown"
    bulb.online = True
    h.faults.arm("stale_result")
    h.faults.arm("result_drop")
    assert await action(False) == "unknown" and h.node.ignored_results >= 1
    for fault, kwargs in [("result_delay", {"delay_ms": 8000}), ("result_wrong_seq", {})]:
        h.faults.arm(fault, **kwargs)
        assert await action() == "unknown"
    actions = h.node_b.actions_run
    h.set_b_wifi(False)
    assert await action() == "failed" and events[-1]["error"] == "unavailable"
    h.set_b_wifi(True)
    h.faults.arm("b_ack_fail")
    assert await action() == "unknown"
    h.faults.arm("b_store_fail")
    assert await action() == "failed" and events[-1]["error"] == "store_error"
    assert h.node_b.actions_run == actions


def test_process_restart_persists_nodes_and_action_counter_independently(tmp_path):
    async def prepare():
        h = SimHub(node_dir=tmp_path / "simulated", clock=SimClock(manual=True))
        await h.start()
        await save_exact(h)
        await h.upload_matcher(33, encode_matcher(AC_PROFILE, [(22, h.ac.bits(22))]))
        rid = (await h.request("action_run", action=241))["request_id"]
        await h.settle()
        await h.stop()
        return h.node.boot_id, rid
    boot, rid = asyncio.run(prepare())
    child = """
import asyncio, json, sys
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock
async def run():
    h = SimHub(node_dir=sys.argv[1], clock=SimClock(manual=True))
    await h.press("call_button")
    await h.settle()
    assert h.net.all_off()
    h.clock.advance(7000)
    await h.press("call_button")
    await h.settle()
    assert h.net.all_on() and h.node_b.actions_run == 1
    await h.start()
    print(json.dumps([h.hello["boot"], h.node.last_rid, h.initial["rules"], h.initial["matchers"]]))
    await h.stop()
asyncio.run(run())
"""
    result = subprocess.run([sys.executable, "-c", child, str(tmp_path / "simulated")],
                            check=True, text=True, capture_output=True, timeout=10)
    next_boot, next_rid, rules, tables = json.loads(result.stdout)
    assert next_boot != boot
    assert (next_rid >> 32) == (int(rid, 16) >> 32)
    assert next_rid - int(rid, 16) == 64  # skipped the unused portion of the first reserved block
    assert rules == [RULE] and tables[0]["slot"] == 33


@pytest.mark.parametrize("lost", ["node_a/alloc", "node_a/marker", "node_b/hw", "installation"])
def test_missing_published_identity_fails_closed_on_reopening(tmp_path, lost):
    async def run():
        h = SimHub(node_dir=tmp_path, clock=SimClock(manual=True))
        await h.start()
        await save_exact(h)
        await h.stop()
        (tmp_path / lost).unlink()
        restored = SimHub(node_dir=tmp_path, clock=SimClock(manual=True))
        await restored.start()
        restored.clock.advance(QUARANTINE_MS)
        await restored.press("call_button")
        await restored.settle()
        assert restored.net.all_off()
        assert restored.node_b.actions_run == 0
        if lost != "node_b/hw":
            assert not restored.initial["execution_enabled"]
        await restored.stop()
    asyncio.run(run())


def test_corrupt_published_bank_cannot_resurrect_rules(tmp_path):
    async def run():
        h = SimHub(node_dir=tmp_path, clock=SimClock(manual=True))
        await h.start()
        await save_exact(h)
        await h.request("rules_clear")
        await h.stop()
        marker = json.loads((tmp_path / "node_a/marker").read_bytes())
        (tmp_path / f"node_a/bank{marker['bank']}").write_bytes(b"truncated")
        recovered = SimHub(node_dir=tmp_path)
        await recovered.start()
        assert recovered.initial["store_state"] == "corrupt" and recovered.initial["rules"] == []
        await error("unavailable", recovered.request("action_run", action=240))
        await recovered.stop()
    asyncio.run(run())


@scenario
async def test_b_reboot_before_ack_or_save_cannot_run_deferred_actions(h, events):
    b = h.node_b
    clock = h.clock
    id1 = P.make_request_id(b.epoch, 1)
    def submit(rid, seq, seen):
        wire = P.encode_fire(P.Fire(2, 240, 1, rid))
        b.on_fire(wire, 1, seq, lambda: seen.append("ack"), lambda data: seen.append(P.decode_result(data).status))
    outcomes = []
    submit(id1, 1, outcomes)
    clock.advance(39)
    assert not b.timeline and b.actions_run == 0
    b.reboot()
    clock.advance(QUARANTINE_MS)
    assert not outcomes and b.actions_run == 0

    id2 = P.make_request_id(b.epoch, 2)
    submit(id2, 2, outcomes)
    clock.advance(40)
    assert outcomes == ["ack"] and b.actions_run == 0
    b.reboot()
    clock.advance(QUARANTINE_MS)
    assert b.actions_run == 0
    id3 = P.make_request_id(b.epoch, 3)
    submit(id3, 3, outcomes)
    clock.advance(40)
    b.wifi_up = False
    clock.advance(10)
    assert outcomes[-1] == P.STATUS_UNAVAILABLE
    b.wifi_up = True
    clock.advance(10_000)
    assert not b.actions_run and h.net.all_off()


@scenario
async def test_b_validates_identity_and_persists_before_any_bulb_action(h, events):
    b = h.node_b
    clock = h.clock
    rid = P.make_request_id(b.epoch, 7)
    wire = P.encode_fire(P.Fire(2, 240, 1, rid))
    ack, results = [], []
    def submit(data=wire, sender=1, seq=7):
        b.on_fire(data, sender, seq, lambda: ack.append(seq), lambda msg: results.append(P.decode_result(msg)))
    for bad in [wire[:-1], wire + b"!", P.encode_fire(P.Fire(1, 240, 1, rid))]:
        submit(bad)
    submit(sender=2)
    submit(seq=-1)
    clock.advance(250)
    assert not ack and not results and not b.seen
    submit()
    submit()  # exact retry while pending, no second execution
    submit(seq=8)  # same ID, wrong FIRE sequence
    submit(P.encode_fire(P.Fire(2, 241, 1, rid)))  # same ID+seq, different payload
    next_wire = P.encode_fire(P.Fire(2, 241, 1, rid + 1))
    submit(next_wire, seq=8)  # competing ID is rejected forever
    clock.advance(40)
    assert ack == [7, 7, 8] and b.actions_run == 0
    clock.advance(10)
    assert b.actions_run == 1 and b.hw == 7
    clock.advance(200)
    assert [(r.fire_seq, r.status) for r in results] == [(8, P.STATUS_BUSY), (7, 1)]
    assert [(t[1], t[2]) for t in b.timeline] == [("ack", rid), ("saved", rid), ("bulbs", rid)]
    submit(next_wire, seq=8)
    clock.advance(40)
    assert results[-1].status == P.STATUS_BUSY and h.net.all_on()
    b.reboot()
    clock.advance(QUARANTINE_MS)
    ack.clear()
    results.clear()
    submit()  # published high-water mark prevents a replay, even after volatile cache loss
    clock.advance(500)
    assert not results and not ack and b.actions_run == 1


@scenario
async def test_usb_event_drop_reorder_and_orphan_experiment_are_observable(h, events):
    await h.request("experiment_start", experiment=EXP)
    h.faults.arm("drop_event", ev="raw")
    await h.press_temperature(20)
    h.faults.arm("reorder_events")
    await h.press_temperature(21)
    await h.press_temperature(22)
    fence = await h.request("list")
    await h.wait_consumed(fence.event_cursor)
    assert [e["seq"] for e in events if e["ev"] == "raw"] == [3, 2]
    assert fence["seq"] == 3
    await h.stop()
    await h.press_temperature(23)
    await h.start()
    assert h.initial["experiment"] == EXP and h.initial["seq"] == 4
    h.restart_node_a()
    await h.start()
    assert h.initial["experiment"] is None and h.initial["seq"] == 0
    assert h.hello["boot"] != fence["boot"]


@scenario
async def test_covered_and_uncovered_steps_and_true_raw_repeat_gap(h, events):
    await h.request("experiment_start", experiment=EXP)
    assert (await h.change_temperature(18, covered=True))["heard"] == []
    assert (await h.change_temperature(21, covered=False))["heard"] == [19, 20, 21]
    await h.press_temperature(22, repeats=1, repeat_gap_ms=61)
    fence = await h.request("list")
    await h.wait_consumed(fence.event_cursor)
    raw = [e for e in events if e["ev"] == "raw"]
    assert len(raw) == fence["seq"] == 5
    assert raw[-1]["start_ms"] - raw[-2]["end_ms"] == 61


@scenario
async def test_persistence_callback_failure_cannot_satisfy_consumed_fence(h, events):
    async def failed(ev):
        raise OSError("fake storage unavailable")
    h.on_event = failed
    await h.request("experiment_start", experiment=EXP)
    await h.press_temperature(22)
    fence = await h.request("list")
    await error("capture_loss", h.wait_consumed(fence.event_cursor, timeout=1))
    assert h.consumer_errors == 1


@scenario
async def test_lost_start_or_stop_must_be_reconciled_by_fence(h, events):
    for op in ("experiment_start", "experiment_stop"):
        h.faults.arm("drop_reply", op=op)
        assert (await error("timeout", h.request(op, experiment=EXP))).unknown
        observation = await h.request("list")
        assert observation["experiment"] == (EXP if op == "experiment_start" else None)
    assert [P.loads_strict(b)["op"] for b in h.sent_lines].count("experiment_start") == 1


def test_explicit_one_node_build_uses_local_bulbs_and_destination():
    async def run():
        h = SimHub(build="one-node", clock=SimClock(manual=True))
        await h.start()
        assert h.hello["build"] == "one-node" and h.node_b is None
        await h.request("code_put", slot=1, code=CODE)
        await error("bad_rule", h.request("rule_put", rule=RULE))
        await h.request("rule_put", rule=[1, 1, 1, 1, 240, 1])
        await h.press("call_button")
        await h.settle()
        assert h.net.all_on() and all(not b.log for b in h.net.unlisted.values())
        await h.stop()
    asyncio.run(run())


@scenario
async def test_four_capture_queue_saturates_and_fence_drains_before_reply(h, events):
    await h.request("experiment_start", experiment=EXP)
    h.node.raw_output_paused = True
    for _ in range(7):
        await h.press_temperature(22)
    assert len(h.node.raw_queue) == 4 and h.node.loss_notice
    fence = await h.request("list")
    await h.wait_consumed(fence.event_cursor)
    assert [e["seq"] for e in events if e["ev"] == "raw"] == [1, 2, 3, 4]
    assert events[-1] == {"ev": "error", "error": "capture_loss"}
    assert fence["seq"] == 7 and fence["capture_loss"]
    h.node.raw_output_paused = False
    await h.press_temperature(23)
    end = await h.request("experiment_stop", experiment=EXP)
    await h.wait_consumed(end.event_cursor)
    assert events[-1]["seq"] == 8 and events[-1]["capture_loss"]
    assert end["capture_loss"]
