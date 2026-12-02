"""Describe observations from Node A's receive-only Coolix decoder."""

# Known codes for cooling at whole-degree settings from 17 to 30°C.
_COOLING_CODES = {
    f"0xB2BF{nibble:X}0": temperature
    for temperature, nibble in enumerate((0, 1, 3, 2, 6, 7, 5, 4, 12, 13, 9, 8, 10, 11), start=17)
}


def describe(code: str | None) -> dict | None:
    if code is None:
        return None
    temperature = _COOLING_CODES.get(code)
    power = "cool" if temperature is not None else "off" if code == "0xB27BE0" else "other"
    return {"state": code, "power": power, "temperature": temperature}


def public(status: dict) -> dict:
    return {"last_seen": describe(status["seen"]), "captures": status["captures"],
            "last_timing_count": status["last_count"]}
