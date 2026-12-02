"""SQLite commits couple each capture with the experiment state derived from it."""

import json
import sqlite3
from pathlib import Path

from .predict import canonical_json


class StateError(Exception):
    def __init__(self, reason, status=409):
        self.reason = reason
        self.status = status
        super().__init__(reason)


class ServerStore:
    def __init__(self, directory: Path, simulated: bool):
        directory.mkdir(parents=True, exist_ok=True)
        name = "simulated" if simulated else "hardware"
        self.db = sqlite3.connect(directory / f"server-{name}.sqlite3", timeout=1)
        # A second daemon cannot mutate an independently cached state for this installation.
        self.db.execute("PRAGMA locking_mode=EXCLUSIVE")
        self.db.execute("PRAGMA journal_mode=WAL")
        self.db.execute("PRAGMA synchronous=FULL")
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS state(id INTEGER PRIMARY KEY CHECK(id=1), data TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS experiments(id TEXT PRIMARY KEY, data TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS captures(id INTEGER PRIMARY KEY, experiment TEXT NOT NULL,
                seq INTEGER NOT NULL, data TEXT NOT NULL);
            CREATE INDEX IF NOT EXISTS stream ON captures(experiment,seq);
        """)
        row = self.db.execute("SELECT data FROM state WHERE id=1").fetchone()
        self.state = (
            json.loads(row[0])
            if row
            else {
                "signals": {},
                "drafts": {},
                "activity": [],
                "experiment": None,
                "learning": None,
                "drift": [],
                "reset": None,
                "inventory": {"codes": [], "matchers": []},
            }
        )
        self.failed = False
        self._summary_experiment = None
        self._summaries = []

    @staticmethod
    def _capture_summary(raw):
        return {k: raw[k] for k in ("seq", "start_ms", "end_ms", "overflow", "capture_loss")}

    def capture_summaries(self, experiment_id):
        """Keep only the selected journal's display fields in memory. Raw data stays on disk."""
        if self._summary_experiment == experiment_id:
            return self._summaries
        rows = [self._capture_summary(raw) for raw in self.prefix(experiment_id, 2**32 - 1)]
        if self.state["experiment"] and experiment_id == self.state["experiment"]["id"]:
            self._summaries = rows
            self._summary_experiment = experiment_id
        return rows

    def save(self, raw=None):
        if self.failed:
            raise StateError("store_error", 503)
        try:
            with self.db:
                if raw is not None:
                    self.db.execute(
                        "INSERT INTO captures(experiment,seq,data) VALUES(?,?,?)",
                        (self.state["experiment"]["id"], raw["seq"], canonical_json(raw)),
                    )
                exp = self.state["experiment"]
                if exp:
                    self.db.execute(
                        "INSERT OR REPLACE INTO experiments VALUES(?,?)", (exp["id"], canonical_json(exp))
                    )
                self.db.execute("INSERT OR REPLACE INTO state VALUES(1,?)", (canonical_json(self.state),))
            if raw is not None and self._summary_experiment == exp["id"]:
                self._summaries.append(self._capture_summary(raw))
        except (sqlite3.Error, ValueError):
            self.failed = True
            raise StateError("store_error", 503) from None

    def raw(self, experiment_id, seq):
        row = self.db.execute(
            "SELECT data FROM captures WHERE experiment=? AND seq=? ORDER BY id LIMIT 1",
            (experiment_id, seq),
        ).fetchone()
        return json.loads(row[0]) if row else None

    def prefix(self, experiment_id, seq):
        for row in self.db.execute(
            "SELECT data FROM captures WHERE experiment=? AND seq<=? ORDER BY id", (experiment_id, seq)
        ):
            yield json.loads(row[0])

    def history(self, experiment_id=None):
        if experiment_id is not None:
            row = self.db.execute("SELECT data FROM experiments WHERE id=?", (experiment_id,)).fetchone()
            return json.loads(row[0]) if row else None
        summary = []
        for (data,) in self.db.execute("SELECT data FROM experiments ORDER BY rowid DESC"):
            exp = json.loads(data)
            summary.append({"id": exp["id"], "status": exp["status"],
                            "attempt_count": sum(len(group) for group in exp["attempts"].values())})
        return summary

    def close(self):
        self.db.close()
