"""Hub errors, shared without importing the transports."""
from __future__ import annotations

from .protocol import ERRORS


class HubError(Exception):
    """A request failed. `.code` is a fixed protocol error code; `.unknown` means a write MAY have happened."""

    def __init__(self, code: str, detail: str = "", *, unknown: bool = False) -> None:
        assert code in ERRORS, code
        super().__init__(f"{code}: {detail}" if detail else code)
        self.code, self.detail, self.unknown = code, detail, unknown
