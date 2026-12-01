# Firmware guide

> **Hardware is not ready for the demo.** The software passed its checks, but the [bench sheet](BENCH.md) is blank. Host tests do not prove that the real GPIO, radio, flash storage, USB connection, Wi-Fi or bulbs work.
>
> **Before starting firmware that can transmit, get approval for its actual radio settings, antenna, location and event, and record it in the bench sheet.** Attach the correct antenna first.

The finale firmware is in `firmware/node`. It builds on Shreyas's DriveLink LoRa code.

Do not flash the old `firmware/polyglot_hub` sketch on a Heltec V3, because its pins conflict with the board.

## Parts

| Part | Use |
|---|---|
| 2 × Heltec WiFi LoRa 32 V3 (ESP32-S3 and SX1262) | Node A and Node B. The one-node backup only needs A |
| VS1838B IR receiver | Receives IR on Node A. There is no IR transmitter |
| 1–3 Philips WiZ bulbs | Must accept the local commands Polyglot uses. Bulbs that require signed commands are unsupported |
| Local 2.4 GHz Wi-Fi | Connects the bulbs to Node B, or to Node A in the one-node build |

### Pins

| Use | GPIO |
|---|---|
| **IR receiver output** | **4** |
| LoRa NSS, SCK, MOSI, MISO | 8, 9, 10, 11 |
| LoRa reset, busy, DIO1 | 12, 13, 14 |
| OLED SDA, SCL, reset | 17, 18, 21 |
| External power control (low means on) | 36 |
| LED | 35 |
| PRG button | 0 |

[`board_config.h`](../firmware/node/include/hardware/board_config.h) defines the board pins and marks its map as **UNVERIFIED**. The IR pin is in [`capture_gpio.h`](../firmware/node/src/polyglot/capture_gpio.h). Check your receiver module's pinout and voltage before connecting it. **Its output must be safe for a 3.3 V GPIO.** Receiver modules do not all use the same pin order.

Holding PRG during a reset starts download mode instead of the firmware. Only hold it to pair **after** the pairing message appears.

## Builds

| PlatformIO environment | Use |
|---|---|
| `polyglot` | Finale firmware for both nodes. The board's ID decides whether it runs as A or B |
| `polyglot_one_node` | Backup in which A controls the bulbs. It shows **ONE-NODE BACKUP** |
| `drivelink` | Original DriveLink firmware (the default environment) |
| `field`, `standalone` | DriveLink outdoor tests |
| `hw_probe` | Hardware check that does not transmit |
| `native` | Host tests for the DriveLink code |

After [installing PlatformIO](DEVELOPMENT.md#set-up), build from the checkout root:

```bash
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio run -d firmware/node -e polyglot -j 2
flock /tmp/polyglot-pio.lock .venv-pio/bin/pio run -d firmware/node -e polyglot_one_node -j 2
```

These commands only build the firmware. The first build downloads its tools and libraries. `flock` stops builds that use the same lock from running at once.

## Configure the nodes

Use a separate local checkout for real settings. `scripts/check.sh` deliberately refuses to run when `secrets.h` is present.

### 1. Enrol the boards

The firmware identifies boards using [`node_roles.h`](../firmware/node/include/config/node_roles.h). Unlisted boards show **Board not enrolled**.

To use different boards, have someone check each board's ID, update the list and review the change. Every ID must be unique and nonzero. Build both nodes from the same version. Do not swap their labels to get past this check.

### 2. Add the local settings

```bash
cp -n firmware/node/include/secrets.example.h firmware/node/include/secrets.h
```

| Setting | Value |
|---|---|
| `POLYGLOT_INSTALLATION_EPOCH` | New nonzero 32-bit number, **the same on A and B**. `0u` turns off automation |
| `POLYGLOT_WIZ_AP` | `false` joins existing Wi-Fi. `true` makes the node that controls the bulbs host a network at `192.168.4.1/24` |
| `POLYGLOT_WIZ_SSID` | Wi-Fi name |
| `POLYGLOT_WIZ_PASSWORD` | Wi-Fi password. It must be 8–63 bytes if the node hosts the network |
| `POLYGLOT_WIZ_PEERS` | 1–3 bulb entries. Leave it empty to turn off bulb control |

List each bulb's MAC address as 12 hexadecimal digits, then its private IPv4 address. End every entry with a comma. These values are examples:

```cpp
#define POLYGLOT_WIZ_PEERS {"020000000001","192.168.1.101"},{"020000000002","192.168.1.102"},
```

Give the bulbs stable addresses on the controlling node's local network. Polyglot does not connect bulbs to Wi-Fi. Each network mode needs its own bench test.

**Keep `secrets.h`, firmware images and other build outputs private.** They can contain your Wi-Fi password. Git ignores `secrets.h` and the usual build outputs, but check `git status` before you commit.

### 3. Check the radio settings

The radio settings are in [`radio_config.h`](../firmware/node/include/config/radio_config.h). **Transmission is enabled in the current file.** A setting in code is not approval for your antenna, location or event. Read the [radio notes](../firmware/node/docs/rf-regulatory-notes.md), then record the approval in the bench sheet.

`scripts/check.sh` checks this file's SHA-256, so any change makes the checks fail. Do not update that value until someone has reviewed the radio change.

## Flash a board

Flashing must be done by someone with the board in front of them. Agents, CI and test scripts must not run this command. Complete the relevant bench steps and radio approval first, and check what is on the board before replacing it.

```bash
scripts/flash.sh
```

The script needs an interactive terminal. It asks for the port, board and build, then requires an exact confirmation. It allows the two-node build on A or B, and the one-node build only on A. **It cannot check that the physical label is right, so check that yourself.**

## Pair the nodes

For the first receive-only test, follow the [bench procedure](BENCH.md#physical-pairing-and-usb-bench-setup) with the epoch set to `0u`. Do not start a paired board that can transmit until the radio is approved.

Once it is approved, do this on each **blank** board:

1. Flash firmware with the shared nonzero epoch.
2. Wait for **Hold PRG 3s to pair**.
3. Hold PRG for three seconds and release it.
4. At **Pair? release then click**, click PRG within five seconds.
5. Let the board save its settings and restart.

Wait at least seven seconds after both boards have restarted before the first action. **Ready** means that the node's own checks passed. It does not qualify the hardware or show that the other node is ready.

Pairing only works on blank storage. If storage is damaged or the epochs do not match, stop and investigate. **Do not erase it just to clear the message.** Erasing it also removes the rules and request history. If A or B loses its storage, plan a new pairing for both nodes with a new epoch.

## Screen messages

| Message | What to check |
|---|---|
| `Board not enrolled` | Board ID and build. Node B cannot use the one-node build |
| `Hold PRG 3s to pair` | Storage is blank and the epoch is set. Pair only after approval |
| `Pair? release then click` | Release PRG, then click it |
| `Saving / checking flash` | Wait, and keep the board powered |
| `Storage / pairing needed` | Check the epoch, storage and pairing |
| `Experiment / receive only` | Rules are paused. Stop the experiment on the page |
| `Link unavailable` | Check the startup wait, radio and pairing |
| `Lights unavailable` | Check the Wi-Fi settings, bulb list and connection |
| `Ready` | This node's checks passed |

## Connect Node A to the laptop

Follow the [bench instructions](BENCH.md#opening-the-page-for-a-physical-bench-run). They use port 8772 and the `data/bench` folder. Check for **HARDWARE** and **Node A connected** before collecting evidence.

USB uses 115200 baud and JSON lines. Close any serial monitor first, because the port should have only one user. Finale firmware does not have DriveLink's serial chat.

Before unplugging the laptop, stop the experiment, wait for **ACTIVE ON NODE** and make sure Node A has its own power. Losing USB during an experiment invalidates it.

## How the firmware is organised

| Path in `firmware/node` | Purpose |
|---|---|
| `src/app/finale_main.cpp` | Starts the node and connects its parts |
| `src/app/finale_capture.*`, `finale_usb.*`, `finale_radio.*` | Connect capture, USB output and radio actions |
| `src/polyglot/capture*` | IR capture, decoding, sequence numbers and loss checks |
| `src/polyglot/frame.*`, `matcher*` | Signal decoding, matching and press timing |
| `src/polyglot/store.*`, `rules.*` | Saved triggers, rules, pairing and request IDs |
| `src/polyglot/serial_api*` | Checks and handles USB commands |
| `src/polyglot/messages.*`, `src/protocol/` | LoRa messages |
| `src/polyglot/wiz*` | Wi-Fi and bulb control |
| `src/link/`, `src/transport/` | DriveLink link, retries, airtime limits and radio |
| `src/display/` | OLED screen |
| `partitions-polyglot.csv` | Flash layout, including Polyglot's 128 KiB partition |

A background task saves to flash while the main loop runs the radio and receiver. **Changes must not block the main loop**, because that can lose captures or delay radio replies.

For more detail, see the [capture](../firmware/node/src/polyglot/capture_integration.md) and [WiZ](../firmware/node/src/polyglot/wiz_integration.md) notes. The [DriveLink README](../firmware/node/README.md) covers the original firmware. Its serial chat and other instructions do not all apply to Polyglot.
