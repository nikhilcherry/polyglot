# Wormhole features merged into Polyglot (2 Dec 2026)

Shreyas's Wormhole firmware (same Heltec V3 boards) adds four things. They are merged into
Polyglot as **new build targets**. The working `polyglot_ac_wired` image is unchanged: its
objects compile to the same machine code, with only debug info differing.

| Wormhole piece | In Polyglot |
|---|---|
| `src/ir/ir_bridge.h` (learn + replay any remote, IRremoteESP8266) | `firmware/node/src/app/finale_ir_bridge.*`, env `polyglot_ac_wired_ir` |
| `src/ble/ble_notify.h` (WH-RING notify + LINK line) | `firmware/node/src/app/finale_ble_notify.h`, env `polyglot_ac_wired_ir_ble` (opt-in) |
| `teach_mcp/server.py` | tools inside the `room-ac` MCP server, `tools/room_ac/room_ac.py` (`python room_ac.py mcp`) |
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
    IRRAW? <offset>                    raw timings of the last UNKNOWN press (24 per line)
    IRBUF <offset> t,t,...             load raw timings to send
    IR SENDRAW <count> <kHz>           send them from A's LED

Any remote the library can't name is kept as raw timings (`IRRX <n> UNKNOWN 0x<hash> <count>`),
so it can still be learned and replayed, from A only (too long for one LoRa message), at an
assumed 38 kHz carrier. Bursts under 12 timings are treated as noise.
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

## Laptop tools (`tools/room_ac/`)
- `room_ac.py`: AC sides (`set --left 25 --right 25`, `stop`, `status`) and the `room-ac` MCP server
  with capture_ir, learn_button, list_devices, send_button, forget_device and one tool per learned
  button (`<device>__<button>`). Learned buttons are stored in `devices.json` next to it.
- `ir_blast.py <device> <button> --via remote --every 1000 --seconds 60`: repeat a learned button.
  Over LoRa, one send a second uses ~9% of the hourly airtime limit per minute.
- Tests: `python test_room_ac.py && python test_teach.py` (fake Node A console, no hardware).

## Tested
- Real recording (9 captures of cool 24 from the AC remote source) through the exact
  injection path on the host: 9/9 decode to `COOLIX 0xB2BF40 24`.
- room_ac fake-console tests (old + new teach tests) and an MCP stdio listing: learned
  buttons appear as `bedroom_fan__speed_up` style tools.
- On hardware (2 Dec): both boards run `polyglot_ac_wired_ir` with A's LED on GPIO19. A answered
  INFO/AUTO/IRRX, B acknowledged AC settings over LoRa, a projector remote was learned through the MCP
  (NEC 0x10C8E11E 32), and its code was queued over LoRa to B. Whether B's LED or the projector reacted
  was not confirmed.
- Earlier note: Untested: IRsend on GPIO19
  and GPIO21 handing the pin back to RMT, BLE on these boards (Wormhole saw one ipc1 stack
  canary boot crash with BLE), and ring_mute on Linux.

## Added after the merge (PR: explode video + PRG ring)
- **PRG ring on the plain `drivelink` node image:** `RING` is now the first quick message. Click RING,
  then the next click sends OK (and back), so one board can mute and unmute the laptop through
  `tools/ring_mute/ring_mute_ble.py` with no USB data cable. Not added to the Polyglot finale images,
  where PRG is the pairing gesture; they use `SAY RING` / `SAY OK` on the console instead.
- **`tools/explode_video/`:** Blender script that renders the explode-and-compress video of the node
  (see its README).
