# Polyglot AC remote

Use your phone to turn a Coolix-compatible AC on or off. Put Node B near the AC with its GPIO21 infrared emitter aimed at the AC receiver. Keep Node A near you. Both boards can run from USB chargers or power banks after flashing. The phone talks directly to the boards, so the laptop can stay disconnected.

1. Open the [Bluetooth AC remote](ac-remote.html) on your phone in Chrome on Android. Turn on Bluetooth and tap **Connect a board**.
2. Choose **Polyglot AC A** to send commands over LoRa to B. If you are within Bluetooth range of B, choose **Polyglot AC B** to control it directly.
3. Enter the six-digit access code shown on Node A. Tap **Turn on** or **Turn off**. On restores the last cooling setting, initially 24°C.

The phone uses MCP over Bluetooth. An `IR SENT` reply means B finished sending the infrared command. The indoor unit's beep or display can confirm reception. Status shows B’s last saved command, including after the phone reconnects.

[Power controls and hardware test results](VERSION_2.md) · [Bluetooth MCP interface](API.md#phone-mcp-over-bluetooth) · [Firmware](FIRMWARE.md)
