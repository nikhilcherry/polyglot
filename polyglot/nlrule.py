"""Offline page grammar for a single taught button or AC range and one light action."""
from __future__ import annotations

import re

from .safety import trigger_name

SOURCE = "Offline parser, no AI"
_ACTION = r"(?:turn|switch) (on|off) (?:my|amma's) light"
_EXACT = re.compile(r"(?:when|if) (?:the )?([a-z][a-z0-9 _]{0,47}) is pressed, ?" + _ACTION)
_NUMBER = r"(-?[0-9]{1,5})(?: ?°c)?"
_BELOW = re.compile(r"if amma sets the ac below " + _NUMBER + r", ?" + _ACTION)
_RANGE = re.compile(r"if amma sets the ac between " + _NUMBER + " and " + _NUMBER + r", ?" + _ACTION)


def _temperature(number: str) -> int:
    t = int(number)
    if not -32768 <= t <= 32767:
        raise ValueError("Temperature is outside the supported range.")
    return t


def parse(sentence: str, signals: list[str]) -> dict:
    if not isinstance(sentence, str) or len(sentence) > 300:
        raise ValueError("Use one short sentence.")
    text = " ".join(sentence.strip().removesuffix(".").lower().replace("’", "'").split())
    if match := _BELOW.fullmatch(text):
        number, action = match.groups()
        condition = {"range": {"below": _temperature(number)}}
    elif match := _RANGE.fullmatch(text):
        low, high, action = match.groups()
        lo, hi = _temperature(low), _temperature(high)
        if not lo <= hi < lo + 16:
            raise ValueError("Use an inclusive range of one to sixteen temperatures.")
        condition = {"range": {"min": lo, "max": hi}}
    elif match := _EXACT.fullmatch(text):
        words, action = match.groups()
        name = trigger_name(words.replace(" ", "_"))
        if name not in signals:
            raise ValueError("Teach that exact button first.")
        condition = {"trigger": name}
    else:
        raise ValueError("Use one AC range or one taught button followed by one light action.")
    return {**condition, "action": f"amma_light_{action}"}
