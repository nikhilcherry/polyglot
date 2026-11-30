"""Validation shared by the restricted light tools and the offline parser."""
from __future__ import annotations

import re
from dataclasses import dataclass

from .protocol import ProtocolError, validate_code

LIGHT_ACTIONS = frozenset({"amma_light_on", "amma_light_off"})
SIGNAL_NAME = re.compile(r"[a-z][a-z0-9_]{0,47}", re.ASCII)


def trigger_name(name: str) -> str:
    if type(name) is not str or not SIGNAL_NAME.fullmatch(name):
        raise ValueError("Use a lowercase signal name with letters, digits and underscores.")
    if name in LIGHT_ACTIONS:
        raise ValueError("Both light action names are reserved. Choose a name for the button.")
    return name


@dataclass(frozen=True)
class LearnVerdict:
    ok: bool
    reason: str
    code: dict | None = None


def judge_captures(first: dict, second: dict) -> LearnVerdict:
    """Judge two independently captured exact IR codes after release checks."""
    try:
        left, right = validate_code(first), validate_code(second)
    except ProtocolError:
        return LearnVerdict(False, "Unsupported code or length. Teach a supported fixed IR button.")
    if left != right:
        return LearnVerdict(False, "The codes differ. Release the remote and press the same button twice.")
    return LearnVerdict(True, "Both presses decoded to the same supported IR code.", left)
