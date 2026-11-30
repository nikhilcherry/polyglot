"""SIMULATED remotes: a fake pulse-distance AC remote and a call-button remote (no hardware, no radio).

Everything here produces raw mark/space timings (microseconds) like Node A's receiver would capture.
`SimAC.bits()` is a simulator-only ground-truth oracle for tests; the solver never sees it.
"""
from __future__ import annotations

import random
from dataclasses import dataclass
from typing import Any

SIMULATED = "SIMULATED"

# Nominal timings of the fake AC remote (us).
H_MARK, H_SPACE, MARK, ZERO, ONE, GAP = 4500, 4400, 560, 560, 1690, 20000

# A hand-written profile (make_profile shape) that frames SimAC signals with margin for the noise levels
# used in tests. Tests may use it to build matcher payloads without depending on the solver.
AC_PROFILE: dict[str, Any] = {
    "version": 1,
    "mark": [400, 760], "zero": [380, 800], "one": [1300, 2100], "gap": [12000, 30000],
    "parts": [{"bits": 24, "header": [[3600, 5400], [3600, 5300]], "stop": True},
              {"bits": 24, "header": [[3600, 5400], [3600, 5300]], "stop": True}],
}

MODES = {"cool": 1, "dry": 2, "fan": 3, "heat": 4}


@dataclass(frozen=True)
class Frame:
    """One physical frame as the receiver hears it."""

    timings: list[int]
    decoded: dict[str, Any] | None  # what a generic IR decoder reports; None for unknown protocols
    label: str = ""


class SimAC:
    """Fake AC remote: 2 parts x 24 bits. byte0=0x24 byte1=0x03 byte2=power/fan byte3=mode<<4|temp-16
    byte4=0 byte5=sum(byte0..4) mod 256. Bits are sent MSB first. Settings other than temperature
    change other bytes, so a changed mode/fan produces a different frame (the matcher must ignore it)."""

    TEMP_MIN, TEMP_MAX = 16, 30

    def __init__(self, seed: int = 1, noise: float = 0.0, mark_bias_us: int = 0, space_bias_us: int = 0,
                 decoded_as: str | None = None) -> None:
        self.rng = random.Random(seed)
        self.noise, self.mark_bias, self.space_bias = noise, mark_bias_us, space_bias_us
        self.decoded_as = decoded_as  # e.g. "AC48": makes a generic decoder report it as a known code
        self.temp, self.mode, self.fan, self.power = 24, "cool", 1, True

    # ----- ground truth (simulator-only)
    def bits(self, temp: int, mode: str | None = None, fan: int | None = None, power: bool | None = None) -> list[str]:
        if type(temp) is not int or not (self.TEMP_MIN <= temp <= self.TEMP_MAX):
            raise ValueError("temperature out of range")
        mode = self.mode if mode is None else mode
        fan = self.fan if fan is None else fan
        power = self.power if power is None else power
        if not isinstance(mode, str) or mode not in MODES or type(fan) is not int or fan not in (0, 1, 2, 3) or type(power) is not bool:
            raise ValueError("unsupported setting")
        b = [0x24, 0x03, (0x80 if power else 0) | (fan << 4) | 0x02, (MODES[mode] << 4) | (temp - 16), 0x00]
        b.append(sum(b) & 0xFF)
        s = "".join(f"{x:08b}" for x in b)
        return [s[:24], s[24:]]

    def _jit(self, v: int, mark: bool) -> int:
        v = v + (self.mark_bias if mark else -self.space_bias)
        if self.noise:
            v = round(v * (1 + self.rng.uniform(-self.noise, self.noise)))
        return max(1, v)

    def timings(self, parts: list[str]) -> list[int]:
        t: list[int] = []
        for i, p in enumerate(parts):
            t += [self._jit(H_MARK, True), self._jit(H_SPACE, False)]
            for c in p:
                t += [self._jit(MARK, True), self._jit(ONE if c == "1" else ZERO, False)]
            t.append(self._jit(MARK, True))
            if i < len(parts) - 1:
                t.append(self._jit(GAP, False))
        return t

    def frame(self, temp: int | None = None, **settings: Any) -> Frame:
        temp = self.temp if temp is None else temp
        parts = self.bits(temp, **settings)
        decoded = None
        if self.decoded_as:
            decoded = {"proto": self.decoded_as, "bits": 48, "value": "0x%012X" % int("".join(parts), 2)}
        return Frame(self.timings(parts), decoded, f"ac {temp}C")


class SimCallButton:
    """Fake Sony-style 12-bit call button (pulse-width). A decoder reports SONY 0xA90."""

    CODE = {"proto": "SONY", "bits": 12, "value": "0xA90"}

    def frame(self) -> Frame:
        v = int(self.CODE["value"], 16)
        t = [2400, 600]
        # Values in the node's code table are in acquisition order. One Sony
        # press contains identical copies; the exact decoder checks agreement.
        for bit in range(self.CODE["bits"] - 1, -1, -1):
            t += [1200 if (v >> bit) & 1 else 600, 600]
        one = t[:-1]
        return Frame(one + [25_000] + one, dict(self.CODE), "call button")


def noise_frame(rng: random.Random, n: int = 7) -> Frame:
    """A random burst the decoder cannot identify (e.g. another room's remote)."""
    return Frame([rng.randint(300, 3000) for _ in range(n)], None, "noise")
