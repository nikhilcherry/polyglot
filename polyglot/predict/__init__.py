"""Host-side pulse-distance prediction API (contracts revision 2).

The contract functions are ``make_profile``, ``frame``, ``solve`` and
``build_matcher``. The others are strict helpers that use the same formats.
"""
from .digest import canonical_json, digest
from .matcher import decode_matcher, encode_matcher
from .profile import frame, make_profile, validate_profile
from .solver import SOLVER_VERSION, build_matcher, solve

__all__ = [
    "SOLVER_VERSION",
    "build_matcher",
    "canonical_json",
    "decode_matcher",
    "digest",
    "encode_matcher",
    "frame",
    "make_profile",
    "solve",
    "validate_profile",
]
