"""Test scenarios A-E as lists of segments (one measurement dwell at one place/condition).

A plan is only a schedule for the operator: nothing here changes RF settings, power or
traffic. Distances are CHECKPOINTS to measure, not range targets.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import List, Optional

DEFAULT_CHECKPOINTS_M = [5, 10, 20, 30, 50, 75, 100, 150, 200]
OPTIONAL_CHECKPOINTS_M = {200}   # "if practical"

CONDITIONS_C = [
    ("LOS", "Clear line of sight", "vertical"),
    ("PARTIAL_OBSTRUCTION", "Partial obstruction (e.g. parked vehicle or pillar between the boards)", "vertical"),
    ("WALL_BUILDING", "Building or wall between the boards", "vertical"),
    ("VEGETATION", "Vegetation (trees/bushes) between the boards", "vertical"),
    ("LOS_ANT_HORIZONTAL", "Clear line of sight, antennas lying horizontal", "horizontal"),
    ("LOS_ANT_TILTED", "Clear line of sight, antennas tilted 45 degrees", "tilted45"),
    ("LOS_REPEAT", "Clear line of sight again (drift check: should match the first LOS)", "vertical"),
]


@dataclass
class Segment:
    segment_id: str
    scenario: str
    label: str
    dwell_s: int
    distance_m: Optional[float] = None
    distance_start_m: Optional[float] = None   # moving tests
    distance_end_m: Optional[float] = None
    condition: str = "LOS"
    orientation: str = "UNKNOWN"
    movement: str = "stationary"
    optional: bool = False
    instructions: str = ""


@dataclass
class Plan:
    scenario: str
    title: str
    segments: List[Segment] = field(default_factory=list)
    safety_notice: str = ""

    def total_dwell_s(self) -> int:
        return sum(s.dwell_s for s in self.segments)


def _fmt_m(d: float) -> str:
    return f"{d:g}"


def build_plan(scenario: str, distances: Optional[List[float]] = None, dwell_s: Optional[int] = None,
               fixed_distance_m: Optional[float] = None) -> Plan:
    sc = scenario.upper()
    if sc == "A":
        d = fixed_distance_m if fixed_distance_m is not None else (distances[0] if distances else 3.0)
        return Plan("A", "Baseline: short distance, stable link", [
            Segment(f"A-{_fmt_m(d)}m-baseline", "A", "Baseline", dwell_s or 300, distance_m=d,
                    condition="LOS", orientation="vertical",
                    instructions="Boards a short distance apart, same antenna orientation, nobody between them. "
                                 "Record weather and antenna details in the metadata."),
        ])
    if sc == "B":
        ds = list(distances) if distances else list(DEFAULT_CHECKPOINTS_M)
        segs = []
        for d in ds:
            segs.append(Segment(f"B-{_fmt_m(d)}m", "B", f"Checkpoint {_fmt_m(d)} m", dwell_s or 180,
                                distance_m=d, condition="LOS", orientation="vertical",
                                optional=d in OPTIONAL_CHECKPOINTS_M,
                                instructions=f"Measure {_fmt_m(d)} m between the antennas (tape/rangefinder/GPS), "
                                             "same height and orientation as before, then keep still."))
        return Plan("B", "Increasing distance", segs)
    if sc == "C":
        if fixed_distance_m is None:
            raise ValueError("scenario C needs a fixed distance (--distance METRES): keep it constant for all conditions")
        segs = []
        for cid, label, orient in CONDITIONS_C:
            segs.append(Segment(f"C-{_fmt_m(fixed_distance_m)}m-{cid}", "C", label, dwell_s or 180,
                                distance_m=fixed_distance_m, condition=cid, orientation=orient,
                                instructions=f"{label}. Distance stays {_fmt_m(fixed_distance_m)} m. "
                                             "Describe the obstruction in the notes."))
        return Plan("C", f"Line of sight vs obstruction at {_fmt_m(fixed_distance_m)} m", segs)
    if sc == "D":
        segs = [
            Segment("D-move-away", "D", "Controlled walk AWAY from the fixed node", dwell_s or 300,
                    condition="LOS", orientation="vertical", movement="away",
                    instructions="Walk at a steady, slow pace in a straight line, carrying one board. "
                                 "Enter start and end distance when asked."),
            Segment("D-move-toward", "D", "Controlled walk TOWARD the fixed node", dwell_s or 300,
                    condition="LOS", orientation="vertical", movement="toward",
                    instructions="Walk back along the same line at the same pace."),
        ]
        return Plan("D", "Movement (controlled, walking pace)", segs,
                    safety_notice="Stationary or walking-pace tests in a PRIVATE, controlled area only. "
                                  "No public roads. Nobody drives. Nothing connects to a vehicle.")
    if sc == "E":
        return Plan("E", "Sustained communication", [
            Segment("E-sustained", "E", "Sustained stationary run", dwell_s or 1200,
                    distance_m=fixed_distance_m if fixed_distance_m is not None else (distances[0] if distances else None),
                    condition="LOS", orientation="vertical",
                    instructions="Leave both boards untouched for the whole run. Note anything that passes "
                                 "between them (people, vehicles) with timestamps."),
        ])
    raise ValueError(f"unknown scenario {scenario!r} (use A, B, C, D or E)")


def describe(plan: Plan) -> str:
    L = [f"Scenario {plan.scenario}: {plan.title}", f"  total dwell {plan.total_dwell_s() // 60} min {plan.total_dwell_s() % 60} s "
         "(plus time to move between checkpoints)"]
    if plan.safety_notice:
        L.append(f"  SAFETY: {plan.safety_notice}")
    for i, s in enumerate(plan.segments, 1):
        d = f"{s.distance_m:g} m" if s.distance_m is not None else "distance entered at the time"
        L.append(f"  {i:2d}. {s.segment_id:28s} {s.dwell_s:5d} s  {d:12s} {s.condition}{'  (optional)' if s.optional else ''}")
    return "\n".join(L)
