# IR prediction experiment (30 Nov 2026, before the event)

Feasibility test only. It isn't in the Polyglot repo, and it hasn't been tested on a real remote.

- `raw.txt`: raw pulse timings for each AC temperature, made by IRremoteESP8266's own encoders (`gen3.cpp`).
- `solve.py`: sees only timings and temperature labels. It looks for a temperature field and any check bytes, then predicts untaught temperatures. If it can't settle on one answer, it abstains.
- Run: `python3 -I robust.py "$PWD/solve.py" raw.txt`

60 encoders: 56 gave data this version could use. Taught 18, 19, 21, 24 and 28, then tested the temperatures in between
(4% timing noise): 38 encoders had every prediction exactly right (228 right, 0 wrong, 108 abstained).
With 3 taught temperatures (18, 21, 28): also 38 encoders, 304 right, 0 wrong, 144 abstained.
Wrong labels (3 runs): abstained every time (336 per run).
Outside the taught range: 2 wrong, both at 16, so only predict inside the range. (Rule added after seeing this.)
12% timing noise: 11 wrong, so captures need a quality check, such as two matching presses.

Limits: simulated signals, and only temperature changes. Real remotes may also send clocks, timers or toggle bits.
