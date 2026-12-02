"""Ring-to-mute, live range readout and walk-away lock for the laptop, over Bluetooth LE.

The board near the laptop runs Polyglot's polyglot_ac_wired_ir_ble image (or Wormhole with its BLE bridge)
and advertises as "WH-RING".
It needs only power (power bank or any USB charger), no data cable to the laptop.

  RING                -> mute          OK -> unmute
  LINK <rssi> <snr> <up>  (sent every second) -> live LoRa range readout + walk-away detection

Walk-away: carry the OTHER board in your pocket. If the LoRa link to it drops below --away-rssi
(or is lost) for --away-secs seconds, the laptop mutes (and locks with --lock). When you come back
it unmutes again (only if the script did the muting).

Usage:  python ring_mute_ble.py                  (mute on RING, range readout, away -> mute)
        python ring_mute_ble.py --lock           (walk-away also locks Windows)
        python ring_mute_ble.py --away-rssi -105 --away-secs 8
        python ring_mute_ble.py --scan           (list nearby BLE devices for 8 s and exit)
"""
import argparse, asyncio, ctypes, subprocess, sys, time, threading
from bleak import BleakClient, BleakScanner

NAME = "WH-RING"
CHAR = "6e400102-b5a3-f393-e0a9-e50e24dcca9e"

ap = argparse.ArgumentParser()
ap.add_argument("--scan", action="store_true")
ap.add_argument("--lock", action="store_true", help="also lock the screen when you walk away")
ap.add_argument("--away-rssi", type=int, default=-95, help="LoRa RSSI (dBm) at or below this counts as away")
ap.add_argument("--away-secs", type=float, default=10.0, help="seconds away before acting")
ARGS = ap.parse_args()

state = {"away": False, "weak_since": None, "muted_by_us": False, "best": None, "worst": None}


def _mute_worker(on):
    if sys.platform == "win32":
        # pycaw/comtypes sets the thread to STA, which breaks bleak (needs MTA), so use its own thread
        from pycaw.pycaw import AudioUtilities
        AudioUtilities.GetSpeakers().EndpointVolume.SetMute(1 if on else 0, None)
    else:
        # Linux (PipeWire or PulseAudio): pactl works on both
        subprocess.run(["pactl", "set-sink-mute", "@DEFAULT_SINK@", "1" if on else "0"], check=False)
    print(("\nMUTED" if on else "\nUNMUTED"), flush=True)


def lock_screen():
    if sys.platform == "win32":
        ctypes.windll.user32.LockWorkStation()
    else:
        subprocess.run(["loginctl", "lock-session"], check=False)


def set_mute(on):
    threading.Thread(target=_mute_worker, args=(on,), daemon=True).start()


def bar(rssi):
    # -40 dBm (next to it) .. -120 dBm (edge of range) -> 0..20 blocks
    n = max(0, min(20, round((rssi + 120) / 80 * 20)))
    return "#" * n + "." * (20 - n)


def handle_link(parts):
    now = time.time()
    if parts[0] == "none":
        print("\rlink: waiting for the other board ...            ", end="", flush=True)
        weak = True
    else:
        rssi, snr, up = int(parts[0]), int(parts[1]), parts[2] == "1"
        state["best"] = rssi if state["best"] is None else max(state["best"], rssi)
        state["worst"] = rssi if state["worst"] is None else min(state["worst"], rssi)
        weak = (not up) or rssi <= ARGS.away_rssi
        print(f"\rLoRa {rssi:4d} dBm  SNR {snr:3d} dB  [{bar(rssi)}]  min {state['worst']} max {state['best']}"
              f"  {'LOST' if not up else ''}      ", end="", flush=True)
    if weak:
        if state["weak_since"] is None:
            state["weak_since"] = now
        if not state["away"] and now - state["weak_since"] >= ARGS.away_secs:
            state["away"] = True
            print("\nAWAY: you walked out of range", flush=True)
            set_mute(True)
            state["muted_by_us"] = True
            if ARGS.lock:
                lock_screen()
    else:
        state["weak_since"] = None
        if state["away"]:
            state["away"] = False
            print("\nBACK: link is strong again", flush=True)
            if state["muted_by_us"]:
                set_mute(False)
                state["muted_by_us"] = False


def on_notify(_, data):
    text = bytes(data).decode(errors="ignore").strip()
    if text.startswith("LINK "):
        try:
            handle_link(text.split()[1:])
        except Exception as e:
            print("bad LINK line:", text, e, flush=True)
        return
    print(f"\nheard: {text!r}", flush=True)
    t = text.upper()
    if t == "RING":
        set_mute(True)
    elif t == "OK":
        set_mute(False)


async def scan():
    for d in await BleakScanner.discover(timeout=8.0):
        print(d.address, d.name)


async def listen(addr):
    while True:
        try:
            async with BleakClient(addr) as client:
                print("\nconnected", addr, flush=True)
                await client.start_notify(CHAR, on_notify)
                while client.is_connected:
                    await asyncio.sleep(1)
            print("\ndisconnected", addr, flush=True)
        except Exception as e:
            print("\nble error", addr, e, flush=True)
        await asyncio.sleep(2)


async def run():
    # connect to EVERY WH-RING board in range (the one that sent the ring never hears it, the other does)
    tasks = {}
    while True:
        for d in await BleakScanner.discover(timeout=6.0):
            if d.name == NAME and d.address not in tasks:
                print("found", d.address, flush=True)
                tasks[d.address] = asyncio.create_task(listen(d.address))
        await asyncio.sleep(1)


if __name__ == "__main__":
    asyncio.run(scan() if ARGS.scan else run())
