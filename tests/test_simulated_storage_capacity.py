"""Exercise the removal reserve through normal simulated USB requests."""
import asyncio

import pytest

from polyglot.hub import HubError
from polyglot.simhub import SimHub
from polyglot.simnode import SimClock
from polyglot.simremote import SimCallButton


async def exercise_capacity(fill_journal):
    hub = SimHub(clock=SimClock(manual=True))
    await hub.start()
    try:
        code = SimCallButton.CODE
        first_rule = [1, 1, 1, 2, 240, 1]
        second_rule = [1, 2, 1, 2, 241, 1]
        await hub.request("code_put", slot=1, code=code)
        await hub.request("rule_put", rule=first_rule)
        await hub.request("rule_put", rule=second_rule)
        if fill_journal:
            # Provision used slot one. Exercise the other slots through USB.
            generation = (await hub.request("list"))["generation"]
            for i in range(generation, 512):
                await hub.request("code_put", slot=2, code=dict(code, value=f"0x{i % 2:03X}"))
            full = await hub.request("list")
            assert full["generation"] == 512
            with pytest.raises(HubError) as refused:
                await hub.request("rule_put", rule=[1, 3, 1, 2, 240, 1])
            assert refused.value.code == "full"

        before = await hub.request("list")
        if not fill_journal:
            hub.faults.arm("store_full")
        await hub.request("rule_del", id=1)
        after_delete = await hub.request("list")
        assert after_delete["rules"] == [second_rule]
        assert after_delete["generation"] == before["generation"] + 1

        hub.faults.arm("store_interrupt")
        with pytest.raises(HubError) as cut:
            await hub.request("rules_clear")
        assert cut.value.code == "store_error"
        hub.node.reboot()
        await hub.stop()
        await hub.start()
        assert hub.initial["rules"] == [second_rule]
        if not fill_journal:
            hub.faults.arm("store_full")
        await hub.request("rules_clear")
        await hub.request("rules_clear")  # replay does not consume another generation
        hub.node.reboot()
        await hub.stop()
        await hub.start()
        assert hub.initial["rules"] == []
        assert hub.initial["codes"] == before["codes"]
        assert hub.initial["generation"] == before["generation"] + 2
        assert hub.node_b.actions_run == 0
    finally:
        await hub.stop()


@pytest.mark.parametrize("fill_journal", [False, True], ids=["injected-full", "512-publications"])
def test_exhausted_node_can_remove_and_verify_rules(fill_journal):
    asyncio.run(exercise_capacity(fill_journal))
