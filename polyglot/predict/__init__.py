"""Host-side pulse-distance prediction API (contracts revision 1)."""


def make_profile(captures):
    raise NotImplementedError("profile learning is not built")


def frame(raw, profile):
    raise NotImplementedError("framing is not built")


def solve(training, target):
    raise NotImplementedError("prediction is not built")


def build_matcher(training, lo, hi):
    raise NotImplementedError("matcher construction is not built")
