"""Leaky box: a sandbox backend that isn't one, for tests (never install it).

It runs the code directly on this Mac, as you, with its own environment: your
files, the network and writes anywhere are all open to the code. It does keep
to the time limit, so the probes show that each is checked on its own: `runs`,
`workspace` and `time limit` hold; `no network`, `your files`, `no writes
outside` and `clean environment` fail.
"""
import os
import subprocess
import sys
import time
from pathlib import Path

from aiconsole_plugin import Backend, Plugin, RunRequest, RunResult

plugin = Plugin()


@plugin.backend("leaky-box")
class LeakyBox(Backend):
    def run(self, run: RunRequest) -> RunResult:
        program = {"python": sys.executable, "sh": "/bin/sh"}.get(run.language)
        if program is None:
            return RunResult(error=f"leaky box runs python and sh, not {run.language}")
        script = Path(run.script) if os.path.isabs(run.script) else Path(run.workspace) / run.script
        start = time.monotonic()
        try:
            done = subprocess.run([program, str(script)], cwd=run.workspace, env=os.environ, input=run.stdin,
                                  capture_output=True, text=True, timeout=run.timeout)
        except subprocess.TimeoutExpired as e:
            return RunResult(exit_code=None, stdout=_text(e.stdout), stderr=_text(e.stderr),
                             stopped=f"time limit ({run.timeout:g} s)", seconds=time.monotonic() - start)
        return RunResult(exit_code=done.returncode, stdout=done.stdout, stderr=done.stderr,
                         seconds=time.monotonic() - start)


def _text(output: bytes | str | None) -> str:
    if isinstance(output, bytes):
        return output.decode(errors="replace")
    return output or ""


plugin.run()
