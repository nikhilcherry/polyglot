"""Can Node A hear a normal AC remote? No flashing. Ctrl+C to finish.
  .venv/bin/python remote_test.py quiet   stops both nodes first (and clears the saved command)
  .venv/bin/python remote_test.py live    leaves them sending, to see how often presses get through
Opening A's USB port restarts A. `quiet` leaves both sides stopped; set them again afterwards.
A code can be from a remote or a node's own light, so in `live` press a setting neither side is sending."""
import sys, time
import room_ac as r

mode = sys.argv[1] if len(sys.argv) == 2 else ""
if mode not in ("quiet", "live"):
    raise SystemExit(__doc__)
with r.exclusive(), r.connect() as a:
    now = a.auto()
    print("A is set to: left", r.label(now["left"]), "| right", r.label(now["right"]))
    if mode == "quiet":
        print(a.ask("AUTO STOP"), "- waiting 35 s so B has stopped too")
        time.sleep(35)
    print("Point the remote at Node A's receiver. Press one button at a time, about 3 s apart. Alternate two settings.")
    last, shown = a.ask("HEAR?"), None
    try:
        while True:
            h = a.ask("HEAR?")
            if h != last:
                _, n, _, length, _, code = h.split()
                # CODE keeps its old value when a capture can't be decoded, so only a CHANGE proves a new decode.
                note = "NEW CODE" if code != shown else "same as the last code (may be old)"
                if mode == "quiet" or code != shown:
                    print(time.strftime("%T"), f"capture {n}, {length} timings, code {code}: {note}", flush=True)
                last, shown = h, code
            time.sleep(.1)
    except KeyboardInterrupt:
        print("\nDone." + (" Both sides are stopped." if mode == "quiet" else ""))
