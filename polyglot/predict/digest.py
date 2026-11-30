"""Canonical JSON and SHA-256 helpers shared by profile, model and lock digests."""
import hashlib
import json


def _check(value):
    if value is None or type(value) in (bool, int):
        return
    if type(value) is str:
        value.encode("utf-8")  # reject lone surrogates
        return
    if type(value) in (list, tuple):
        for item in value:
            _check(item)
        return
    if type(value) is dict:
        for key, item in value.items():
            if type(key) is not str:
                raise ValueError("canonical JSON keys must be strings")
            key.encode("utf-8")
            _check(item)
        return
    raise ValueError("canonical JSON allows only objects, arrays, text, integers, booleans and null")


def canonical_json(value):
    """Sorted-key, ASCII-escaped, compact JSON text. Floats are refused."""
    _check(value)
    return json.dumps(value, sort_keys=True, ensure_ascii=True,
                      separators=(",", ":"), allow_nan=False)


def digest(value):
    """Lowercase SHA-256 of the canonical JSON. An integrity check only."""
    return hashlib.sha256(canonical_json(value).encode("utf-8")).hexdigest()
