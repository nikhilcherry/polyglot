# Wormhole features merged into Polyglot (2 Dec 2026)

Shreyas's Wormhole firmware (same Heltec V3 boards) adds four things. They are merged into
Polyglot as **new build targets**. The working `polyglot_ac_wired` image is unchanged: its
objects compile to the same machine code, with only debug info differing.

| Wormhole piece | In Polyglot |
|---|---|
| `src/ir/ir_bridge.h` (learn + replay any remote, IRremoteESP8266) | `firmware/node/src/app/finale_ir_bridge.*`, env `polyglot_ac_wired_ir` |
| `src/ble/ble_notify.h` (WH-RING notify + LINK line) | `firmware/node/src/app/finale_ble_notify.h`, env `polyglot_ac_wired_ir_ble` (opt-in) |
| `teach_mcp/server.py` | tools inside the `room-ac` MCP server (`~/Projects/whackiest-2026/room_ac/room_ac.py`) |
| `ring_mute/ring_mute_ble.py` | `tools/ring_mute/ring_mute_ble.py` (Windows as before, plus Linux via pactl/loginctl) |

## Pins
- Receiver: GPIO4 (unchanged, Polyglot's own capture). No second IR driver is added on it:
  each finished capture is handed to IRremoteESP8266's decoders.
- Node A LED: **GPIO19** in the new images (rewired board). `polyglot_ac_wired` still uses GPIO5.
- Node B LED: GPIO21 (also the OLED reset line, so B's screen stays off as before).
- Replays borrow the LED pin from the AC sender's RMT channel under the same transmitter
  reservation, then hand it back. An AC repeat and a replay never overlap.

## Node A USB console (one line in, one line out)
    IRRX?                              -> IRRX <n> <PROTO> <0xHEX> <bits>   |  IRRX <n> NONE
    IR SEND <PROTO> <0xHEX> <bits>     -> IRTX OK|FAILED|BUSY|ERROR ...     (A's LED)
    IR REMOTE <PROTO> <0xHEX> <bits>   -> IRTX QUEUED LORA ...              (B's LED)
    @ir send ... / @ir remote ...      same, Wormhole spelling
    SAY <text>                         (BLE image only) LoRa text to B, for RING / OK

Difference from Wormhole: A does not print `IRRX` lines unprompted, because A's console is
request/reply and room_ac.py would read a stray line as a reply. The host polls `IRRX?`,
whose counter shows a new press.
A's receiver ignores captures from 0.5 s before to 0.5 s after its own sends. So while A is
repeating an AC command every second, learning misses most presses: stop the AC loop first.
LoRa replay: `IR <PROTO> <0xHEX> <bits>` must fit 46 bytes (e.g. `IR COOLIX 0xB2BF40 24`).
ACK = B's radio got it, not that B's LED or the device reacted.

## Build (no flashing here)
    export PLATFORMIO_CORE_DIR=~/Projects/polyglot/.pio-core
    cd firmware/node && pio run -e polyglot_ac_wired_ir          # 17.9% flash, 24.8% RAM
    pio run -e polyglot_ac_wired_ir_ble                          # 36.0% flash, 32.5% RAM
Same image for both boards (role from the chip ID). The pairing key comes from
`data/ac-remote/` (private, ignored by git). Without it the build makes a NEW key and
the boards won't pair, so copy it first.

## Tested
- Real recording (9 captures of cool 24 from the AC remote source) through the exact
  injection path on the host: 9/9 decode to `COOLIX 0xB2BF40 24`.
- room_ac fake-console tests (old + new teach tests) and an MCP stdio listing: learned
  buttons appear as `bedroom_fan__speed_up` style tools.
- NOT tested on hardware: the new images have not been flashed. Untested: IRsend on GPIO19
  and GPIO21 handing the pin back to RMT, BLE on these boards (Wormhole saw one ipc1 stack
  canary boot crash with BLE), and ring_mute on Linux.
