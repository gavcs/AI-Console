"""`python3 -m aiconsole_plugin check <plugin folder> [--probes]`: check a plugin as the app would.

It checks the manifest (as the app reads it), then, if the plugin has a program,
starts it as the app does, does the handshake, opens each of its panels and asks
each sandbox backend its state; with --probes, it runs the backend probes too.
Exit code 0 if nothing is wrong, 1 if something is.
"""
from __future__ import annotations

import argparse
import shutil
import tempfile
from collections.abc import Callable
from pathlib import Path

from . import manifest as manifest_mod
from . import ui
from .client import HandshakeError, PluginStartError
from .harness import PluginHarness
from .probes import probe_plugin
from .protocol import CallTimeout, Disconnected, RpcError


class _Out:
    """The report: one line per finding, counting the problems."""

    def __init__(self, write: Callable[[str], None]):
        self.write = write
        self.problems = 0

    def ok(self, text: str) -> None:
        self.write(f"  ok: {text}")

    def bad(self, text: str) -> None:
        self.problems += 1
        self.write(f"  error: {text}")

    def note(self, label: str, text: str) -> None:
        self.write(f"  {label}: {text}")


def check(folder: str | Path, *, probes: bool = False, app_version: str | None = None,
          write: Callable[[str], None] = print) -> int:
    """Check the plugin in `folder`; the report goes to `write`. Returns the exit code."""
    folder = Path(folder).resolve()
    out = _Out(write)
    write(f"Checking the plugin in {folder}")
    report = manifest_mod.check_folder(folder, app_version=app_version)
    for e in report.errors:
        out.bad(e)
    for s in report.skipped:
        out.note("skipped", s)
    for w in report.warnings:
        out.note("warning", w)
    if report.ok:
        m = report.manifest or {}
        kinds = ", ".join(f"{c['kind']} {c['id']}" for c in report.contributions)
        out.ok(f"plugin.json: {m.get('id')} {m.get('version')}, plugin API {m.get('api')} ({kinds})")
        if isinstance(m.get("program"), dict):
            _check_program(folder, report, out)
            if probes:
                for c in report.of("sandbox-backend"):
                    _probe(folder, c["id"], out)
        elif probes and report.of("sandbox-backend"):
            out.bad("--probes: it has sandbox backends but no program")
    write("Result: " + ("ok" if not out.problems else
                        f"{out.problems} problem{'s' if out.problems != 1 else ''}"))
    return 0 if not out.problems else 1


def _check_program(folder: Path, report: manifest_mod.Report, out: _Out) -> None:
    harness = PluginHarness(folder)
    try:
        try:
            result = harness.start()
        except (PluginStartError, HandshakeError) as e:
            out.bad(f"the program: {e}")
            tail = harness.log_text().strip().splitlines()[-8:]
            for line in tail:
                out.note("log", line)
            return
        events = ", ".join(result.get("events", [])) or "none"
        out.ok(f"the program started; handshake: plugin API {result.get('api')}, events: {events}")
        for c in report.of("panel"):
            try:
                content = harness.open_panel(c["id"], chat="check")
            except (RpcError, CallTimeout, Disconnected, KeyError, TypeError) as e:
                out.bad(f"panel {c['id']} doesn't open: {e}")
                continue
            problems = ui.validate(content)
            if problems:
                out.bad(f"panel {c['id']}'s content: " + "; ".join(problems[:5]))
            else:
                out.ok(f"panel {c['id']} opens ({ui.count(content)} widgets)")
        for c in report.of("sandbox-backend"):
            try:
                state = harness.backend_state(c["id"])
            except (RpcError, CallTimeout, Disconnected) as e:
                out.bad(f"sandbox backend {c['id']}: backend/state failed: {e}")
                continue
            if isinstance(state, dict) and state.get("state") == "ready":
                out.ok(f"sandbox backend {c['id']}: ready")
            else:
                out.note("warning", f"sandbox backend {c['id']} isn't ready here: {state}")
    finally:
        code = harness.close()
        if harness.client is not None:
            if code == 0:
                out.ok("the program stopped when asked")
            else:
                out.note("warning", f"the program ended with exit code {code} when asked to stop")


def _probe(folder: Path, backend: str, out: _Out) -> None:
    data = Path(tempfile.mkdtemp(prefix="aiconsole-probes-"))
    try:
        report = probe_plugin(folder, backend, data_dir=data)
    finally:
        shutil.rmtree(data, ignore_errors=True)
    for r in report.results:
        (out.ok if r.ok else out.bad)(f"{backend} probe {r.name}: {r.detail}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python3 -m aiconsole_plugin",
                                     description="Tools for AI Console plugins.")
    commands = parser.add_subparsers(dest="command", required=True)
    c = commands.add_parser("check", help="check a plugin as the app would")
    c.add_argument("folder", help="the plugin's folder (with plugin.json)")
    c.add_argument("--probes", action="store_true", help="also run the sandbox backend probes")
    c.add_argument("--app-version", help="check the plugin's `app` against this AI Console version")
    args = parser.parse_args(argv)
    if args.command == "check":
        return check(args.folder, probes=args.probes, app_version=args.app_version)
    return 2
