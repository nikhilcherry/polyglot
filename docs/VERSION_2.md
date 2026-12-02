# Version 2 · AC power control

**1 December 2026**

The phone remote has two power buttons for a Coolix-compatible AC. After entering the access code, choose **Turn on** to resume cooling at the last setpoint or **Turn off** to send the dedicated power-off code. The first On defaults to 24°C. [Open the AC remote](ac-remote.html)

## Two ways to connect

| Bluetooth device | What happens after you press a button |
|---|---|
| **Polyglot AC A** near you | A sends the command over LoRa to B. B emits infrared on GPIO21 and returns the result to your phone through A. |
| **Polyglot AC B** near the AC | B receives the command directly from your phone and emits the same infrared signal. |

Both boards store the shared installation credentials. A shows the six-digit access code. B runs with its screen off because GPIO21 also serves as OLED reset. Each board needs power. No laptop, Wi-Fi network or internet connection is involved in delivering a power command once the remote page is open.

## Set the temperature and repeat intervals

Place **Node A beside the AC** and aim its GPIO5 emitter at the indoor unit. Connect the [phone remote](ac-remote.html) to **Polyglot AC B**. Choose a whole temperature from 17–30°C and enter the two intervals in milliseconds. Select **Start or update repeat**. You can change all three settings while the repeat is running.

The LoRa interval controls how often B sends the settings to A. The infrared interval controls how often A emits them locally. Enter **1000** in both fields for one second on each link. A waits for the previous infrared command to finish. Radio airtime and retries can delay LoRa messages. A’s screen shows the last setpoint, radio receive count and completed infrared transmit count.

Both boards can run from separate power supplies after Bluetooth disconnects. **Stop repeat** on B sends a stop message to A. If the radio connection drops, A stops after one requested radio interval plus two seconds. A remembers whether its emitter is enabled. After B loses power, select **Start or update repeat** to resume.

## What changed

- Both boards now serve an AC-only MCP interface over Bluetooth. The phone discovers three tools for power on, power off and status. Connecting and unlocking leave the AC alone.
- B sends a Coolix infrared frame and its repeat on demand. Sending Off preserves the last cooling setpoint across restarts. Powering up either board leaves the emitter idle.
- The relay returns B’s result to A and recognizes repeated copies of a radio request. After an interrupted phone command, reconnect and select **Read AC status** to check B’s record.
- **IR SENT** means B finished emitting. The AC’s beep or display provides the appliance-side check. A can independently decode infrared on GPIO4 when its receiver faces the emitter.

## Verification

Both enrolled boards were flashed and their installed applications verified byte for byte. On the bench, a Bluetooth On request sent directly to B returned `IR SENT 24C`. Through A, a status request returned `STATUS 24C` and an Off request returned `IR SENT OFF` over LoRa. These initial measurements used the underlying Bluetooth command interface.

With both boards disconnected from the laptop’s USB ports, two independent MCP clients authenticated and discovered all three tools on the physical boards. A Bluetooth client read `STATUS OFF` directly from B. Desktop Chrome ran the phone page, connected to A, and received `STATUS OFF` from B through LoRa. In a subsequent physical MCP test through A, B acknowledged On with `IR SENT 24C` in 3.25 seconds and Off with `IR SENT OFF` in 2.30 seconds. A separate status request then returned `STATUS OFF`. Some closely spaced Bluetooth writes had failed during setup. The completed test spaced 20-byte writes by 75 ms, and the phone page now uses that pacing between fragments. Phone-sized browser tests and the MCP Python client also exercised the protocol against test devices.

The compiled sender test decodes B’s generated power-on frame as `0xB2BF40` at 24°C and its power-off frame as `0xB27BE0` using Node A’s decoder. An earlier optical alignment test received three of three short reference bursts on A. The indoor unit’s response to this run still needs a beep or display observation with B aimed at the AC.

In the B-to-A repeat test, A completed three GPIO5 infrared transmissions from three successive LoRa messages, ten seconds apart. Its GPIO4 receiver captured three bursts and decoded the Coolix state `0xB2BF40` (cooling at 24°C). This bench test verified the signal at the receiver. The indoor unit’s response requires observation at the AC.

With the adjustable firmware, a Bluetooth MCP request on B selected 25°C with 1,000 ms on each link. A acknowledged the new settings over LoRa while powered away from the laptop. Over five seconds, A’s radio receive count rose from 47 to 52 and its completed infrared count rose from 73 to 78. The AC itself was outside the bench measurement.

[Bluetooth MCP interface](API.md#phone-mcp-over-bluetooth) · [Firmware and wiring](FIRMWARE.md)

## Performance changes

| Local measurement | Before | Version 2 |
|---|---:|---:|
| Deliver 1,000 queued events to the host consumer, median of 35 bursts | 6.35 ms | 1.17 ms |
| Build a dashboard snapshot from 250 captures of 1,001 timings each, median of 21 reads | 19.13 ms | 0.99 ms |
| OLED page writes in ten seconds with an unchanged display, instrumented driver | 320 | 0 |

The host drains queued events together and keeps a compact journal summary for the dashboard. Prediction still reads the original timings. The OLED sends an initial frame and redraws when the displayed status changes. Production builds also dropped 84 unused IR library objects.
