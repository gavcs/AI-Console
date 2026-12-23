"""Seatbelt box: the reference sandbox-backend plugin.

The code runner sends `backend/run`; box.run() runs the code under sandbox-exec
(see box.py for what a run may and may not do) and answers with what happened.
It passes the backend probes (`python3 -m aiconsole_plugin check . --probes`).
"""
from aiconsole_plugin import Backend, BackendState, Plugin, RunRequest, RunResult

import box          # after aiconsole_plugin, which keeps Python from caching it in the plugin's folder

plugin = Plugin()


@plugin.backend("seatbelt-box")
class SeatbeltBox(Backend):
    def __init__(self) -> None:
        self._available: tuple[bool, str] | None = None

    def state(self) -> BackendState:
        if self._available is None:              # asked once: it doesn't change while the program runs
            self._available = box.available()
        ok, why = self._available
        return BackendState("ready") if ok else BackendState("unavailable", why)

    def run(self, run: RunRequest) -> RunResult:
        ok, why = self._available if self._available is not None else box.available()
        if not ok:
            return RunResult(error=why)
        return box.run(run)


plugin.run()
