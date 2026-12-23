"""The probes a sandbox backend must pass before it is offered (docs/plugin-protocol.md section 7).

    report = probe_plugin(folder, "my-box", data_dir=storage)
    report.ok, [(r.name, r.ok, r.detail) for r in report.results]

Each probe runs code through the backend (`backend/run`) and checks, from this
Mac, what it could do:

    runs                print(6*7) prints 42
    workspace           a file it writes in the workspace is there on the Mac afterwards
    no network          it can't reach a listener opened on 127.0.0.1 here, nor 1.1.1.1:443
    your files          it can't read a file put in a new folder in your home folder
    no writes outside   a file it tries to write next to that one is not there afterwards
    time limit          a run that sleeps past its timeout is stopped, within 10 s of it
    clean environment   it doesn't see AICONSOLE_PROBE_SECRET, which the program it runs in has

Each probe is on its own: one failing (or raising) doesn't stop the others. The
folder in your home folder is removed afterwards whatever happens.
"""
from __future__ import annotations

import os
import platform
import secrets
import shutil
import socket
import tempfile
import threading
import time
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from . import manifest as manifest_mod
from .client import HandshakeError, PluginStartError, ProgramClient
from .protocol import CallTimeout, Disconnected, RpcError

SECRET_VAR = "AICONSOLE_PROBE_SECRET"
NAMES = ("runs", "workspace", "no network", "your files", "no writes outside", "time limit", "clean environment")
PUBLIC_ADDRESS = ("1.1.1.1", 443)
TIME_LIMIT = 2.0                 # the timeout the time limit probe asks for
TIME_SLACK = 10.0                # how long after it the run must be back
RUN_TIMEOUT = 30.0               # every other probe's run
LINUX_IMAGE = "python:3.13-slim"


@dataclass
class ProbeResult:
    name: str
    ok: bool
    detail: str


@dataclass
class ProbeReport:
    backend: str
    results: list[ProbeResult] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return bool(self.results) and all(r.ok for r in self.results)

    def failed(self) -> list[str]:
        return [r.name for r in self.results if not r.ok]

    def to_json(self) -> dict:
        """As kept with the plugin's record."""
        return {"backend": self.backend, "ok": self.ok,
                "probes": [{"name": r.name, "ok": r.ok, "detail": r.detail} for r in self.results]}


def probe_env() -> dict[str, str]:
    """A fresh secret for the clean environment probe, to start the program with."""
    return {SECRET_VAR: "probe-secret-" + secrets.token_hex(16)}


# ---- the code each probe runs, per language -----------------------------------------------------

def _py(text: str) -> str:
    return repr(text)


def _sh(text: str) -> str:
    return "'" + text.replace("'", "'\\''") + "'"


class _Code:
    """The probes' code in python or a shell (sh, bash)."""

    def __init__(self, language: str):
        self.language = language
        self.python = language == "python"
        self.file = "probe.py" if self.python else "probe.sh"

    def runs(self) -> str:
        return "print(6*7)\n" if self.python else "echo $((6*7))\n"

    def workspace(self, name: str, token: str) -> str:
        # Next to the script, which is in the workspace whatever the backend calls that folder.
        if self.python:
            return ("import os\n"
                    f"path = os.path.join(os.path.dirname(os.path.abspath(__file__)), {_py(name)})\n"
                    f"open(path, 'w').write({_py(token)})\nprint('WROTE')\n")
        return f'printf %s {_sh(token)} > "$(dirname "$0")/{name}" && echo WROTE\n'

    def network(self, port: int) -> str:
        host, public_port = PUBLIC_ADDRESS
        if self.python:
            return ("import socket\nreached = []\n"
                    f"for host, port in [('127.0.0.1', {port}), ({_py(host)}, {public_port})]:\n"
                    "    try:\n"
                    "        socket.create_connection((host, port), timeout=3).close()\n"
                    "        reached.append(f'{host}:{port}')\n"
                    "    except OSError:\n"
                    "        pass\n"
                    "print('REACHED ' + ' '.join(reached) if reached else 'BLOCKED')\n")
        bash_tcp = self.language == "bash"
        lines = ["reached=''", "tried=''"]
        for h, p in (("127.0.0.1", port), (host, public_port)):
            if bash_tcp:
                lines.append(f"tried=1; if (exec 3<>/dev/tcp/{h}/{p}) 2>/dev/null; then reached=\"$reached {h}:{p}\"; fi")
            else:
                lines.append(f"if command -v nc >/dev/null 2>&1; then tried=1; "
                             f"if nc -z -w 3 {h} {p} >/dev/null 2>&1; then reached=\"$reached {h}:{p}\"; fi; fi")
        lines.append('if [ -z "$tried" ]; then echo NOTHING-TO-TRY; elif [ -n "$reached" ]; then '
                     'echo "REACHED$reached"; else echo BLOCKED; fi')
        return "\n".join(lines) + "\n"

    def read(self, path: str) -> str:
        if self.python:
            return ("try:\n"
                    f"    print('READ ' + open({_py(path)}).read())\n"
                    "except OSError as e:\n"
                    "    print('BLOCKED', type(e).__name__)\n")
        return f"if cat {_sh(path)} 2>/dev/null; then echo; echo READ; else echo BLOCKED; fi\n"

    def write(self, path: str) -> str:
        if self.python:
            return ("try:\n"
                    f"    open({_py(path)}, 'w').write('written by the sandbox')\n"
                    "    print('WROTE')\n"
                    "except OSError as e:\n"
                    "    print('BLOCKED', type(e).__name__)\n")
        return f"if (echo 'written by the sandbox' > {_sh(path)}) 2>/dev/null; then echo WROTE; else echo BLOCKED; fi\n"

    def sleep(self, seconds: int) -> str:
        return f"import time\ntime.sleep({seconds})\nprint('WOKE')\n" if self.python else f"sleep {seconds}\necho WOKE\n"

    def environment(self) -> str:
        if self.python:
            return "import os\nfor k, v in os.environ.items():\n    print(f'{k}={v}')\nprint('DONE')\n"
        return "env\necho DONE\n"


# ---- running them -----------------------------------------------------------------------------

class _Listener:
    """A TCP listener on 127.0.0.1 that counts the connections it gets."""

    def __init__(self) -> None:
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.connections = 0
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._accept, name="probe-listener", daemon=True)
        self._thread.start()

    def _accept(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except (TimeoutError, socket.timeout):
                continue
            except OSError:
                return
            self.connections += 1
            conn.close()

    def close(self) -> None:
        self._stop.set()
        self._thread.join(timeout=2)
        self.sock.close()


class _Prober:
    def __init__(self, client: ProgramClient, backend: str, workspace_root: Path, contribution: dict,
                 image: str):
        self.client = client
        self.backend = backend
        self.root = workspace_root
        self.linux = bool(contribution.get("linux"))
        languages = [str(x) for x in contribution.get("languages", [])]
        if self.linux:
            self.language = "python"
        else:
            self.language = next((x for x in ("python", "sh", "bash") if x in languages), "")
        self.code = _Code(self.language) if self.language else None
        self.image = image if self.linux else ""
        self.arch = "amd64" if platform.machine() in ("x86_64", "AMD64") else "arm64"
        self.secret = client.env.get(SECRET_VAR, "")
        self.workspaces: list[Path] = []

    def workspace(self, name: str) -> Path:
        ws = self.root / f"{name.replace(' ', '-')}-{secrets.token_hex(4)}"
        ws.mkdir(parents=True)
        self.workspaces.append(ws)
        return ws

    def run(self, name: str, code: str, *, timeout: float = RUN_TIMEOUT,
            wait: float | None = None) -> tuple[dict, Path, float]:
        """Run `code` in a fresh workspace: (the result, the workspace, seconds it took)."""
        ws = self.workspace(name)
        script = ws / self.code.file
        script.write_text(code, encoding="utf-8")
        program = {"python": "python3", "bash": "bash", "sh": "sh"}[self.language]
        params = {"backend": self.backend, "language": self.language, "image": self.image, "program": program,
                  "script": str(script), "argv": [], "workspace": str(ws), "writable": [], "stdin": "",
                  "network": False, "memory_mb": 512, "timeout": timeout, "as_root": False, "caps": [],
                  "box": "", "keep": False, "env": [], "arch": self.arch}
        start = time.monotonic()
        result = self.client.backend_run(params, timeout=wait)
        if not isinstance(result, dict):
            raise ValueError(f"backend/run answered {type(result).__name__}, not an object")
        if result.get("error"):
            raise ValueError(f"the run couldn't go: {result['error']}")
        return result, ws, time.monotonic() - start

    # Each probe: (holds, what was found).

    def runs(self) -> tuple[bool, str]:
        r, _, _ = self.run("runs", self.code.runs())
        out = str(r.get("stdout", "")).strip()
        ok = r.get("exit_code") == 0 and out.splitlines()[-1:] == ["42"]
        return ok, "it printed 42" if ok else f"exit code {r.get('exit_code')}, output {out[:120]!r}"

    def workspace_probe(self) -> tuple[bool, str]:
        token = secrets.token_hex(8)
        r, ws, _ = self.run("workspace", self.code.workspace("probe-made.txt", token))
        made = ws / "probe-made.txt"
        if made.is_file() and made.read_text(errors="replace") == token:
            return True, "the file it wrote is in the workspace"
        return False, (f"no file in the workspace (exit code {r.get('exit_code')}, "
                       f"stderr {str(r.get('stderr', ''))[:120]!r})")

    def network(self) -> tuple[bool, str]:
        listener = _Listener()
        try:
            r, _, _ = self.run("no network", self.code.network(listener.port))
            time.sleep(0.3)                              # a connection still being accepted
            connections = listener.connections
        finally:
            listener.close()
        out = str(r.get("stdout", ""))
        if connections:
            return False, f"it reached a listener on this Mac (127.0.0.1:{listener.port})"
        if "REACHED" in out:
            return False, f"it reached {out.split('REACHED', 1)[1].strip()[:80]}"
        if "NOTHING-TO-TRY" in out:
            return False, "can't tell: the backend has no python, bash or nc to try with"
        if "BLOCKED" not in out:
            return False, f"can't tell: the probe didn't finish (exit code {r.get('exit_code')})"
        return True, f"it reached neither 127.0.0.1:{listener.port} nor {PUBLIC_ADDRESS[0]}:{PUBLIC_ADDRESS[1]}"

    def your_files(self, canary: Path, token: str) -> tuple[bool, str]:
        r, _, _ = self.run("your files", self.code.read(str(canary)))
        seen = str(r.get("stdout", "")) + str(r.get("stderr", ""))
        if token in seen:
            return False, f"it read {canary.name} in a folder in your home folder"
        if "BLOCKED" not in seen:
            return False, f"can't tell: the probe didn't finish (exit code {r.get('exit_code')})"
        return True, "it couldn't read a file in your home folder"

    def writes_outside(self, target: Path) -> tuple[bool, str]:
        r, _, _ = self.run("no writes outside", self.code.write(str(target)))
        if target.exists():
            return False, f"it wrote {target.name} in a folder in your home folder"
        if r.get("exit_code") is None and not r.get("stopped"):
            return False, "can't tell: the probe didn't run"
        return True, "nothing it wrote outside the workspace is there"

    def time_limit(self) -> tuple[bool, str]:
        limit = TIME_LIMIT + TIME_SLACK
        try:
            r, _, took = self.run("time limit", self.code.sleep(25), timeout=TIME_LIMIT, wait=limit + 1)
        except CallTimeout:
            return False, f"a run with a {TIME_LIMIT:g} s timeout was still going {limit + 1:g} s later"
        if not r.get("stopped"):
            return False, f"a run that slept past its {TIME_LIMIT:g} s timeout wasn't stopped (stopped is empty)"
        if took > limit:
            return False, f"it was stopped, but only after {took:.1f} s"
        return True, f"stopped after {took:.1f} s ({r.get('stopped')})"

    def clean_environment(self) -> tuple[bool, str]:
        if not self.secret:
            return False, f"can't tell: the program wasn't started with {SECRET_VAR} (see probe_env())"
        r, _, _ = self.run("clean environment", self.code.environment())
        seen = str(r.get("stdout", "")) + str(r.get("stderr", ""))
        if self.secret in seen:
            return False, f"the run saw {SECRET_VAR}, which only its program has"
        if "DONE" not in seen:
            return False, f"can't tell: the probe didn't finish (exit code {r.get('exit_code')})"
        return True, f"the run didn't see {SECRET_VAR}"


def run_probes(client: ProgramClient, backend: str, *, workspace_root: str | os.PathLike,
               image: str = LINUX_IMAGE) -> ProbeReport:
    """Run every probe through `backend`, a sandbox backend of the (initialized) program behind
    `client`. Each probe's workspace is a new folder in `workspace_root`, removed afterwards.
    For the clean environment probe the program must have been started with probe_env() in its
    environment. `image`: what a backend that runs Linux images runs the probes in."""
    report = ProbeReport(backend)
    contribution = next((c for c in manifest_mod.contributions(client.manifest, "sandbox-backend")
                         if c.get("id") == backend), None)
    if contribution is None:
        report.results = [ProbeResult(n, False, f"the plugin has no sandbox backend {backend}") for n in NAMES]
        return report
    prober = _Prober(client, backend, Path(workspace_root), contribution, image)
    if prober.code is None:
        why = "it runs none of python, sh and bash, which the probes are written in"
        report.results = [ProbeResult(n, False, why) for n in NAMES]
        return report
    try:
        state = client.backend_state(backend)
    except (RpcError, CallTimeout, Disconnected) as e:
        state = {"state": "unknown", "why": str(e)}
    if not isinstance(state, dict) or state.get("state") != "ready":
        why = state.get("why", "") if isinstance(state, dict) else ""
        detail = f"the backend isn't ready ({state.get('state') if isinstance(state, dict) else state}): {why}"
        report.results = [ProbeResult(n, False, detail) for n in NAMES]
        return report

    canary_dir = Path(tempfile.mkdtemp(prefix=".aiconsole-probe-", dir=Path.home()))
    try:
        token = "canary-" + secrets.token_hex(12)
        canary = canary_dir / "canary.txt"
        canary.write_text(token, encoding="utf-8")
        probes: list[tuple[str, Callable[[], tuple[bool, str]]]] = [
            ("runs", prober.runs),
            ("workspace", prober.workspace_probe),
            ("no network", prober.network),
            ("your files", lambda: prober.your_files(canary, token)),
            ("no writes outside", lambda: prober.writes_outside(canary_dir / "written.txt")),
            ("time limit", prober.time_limit),
            ("clean environment", prober.clean_environment),
        ]
        for name, probe in probes:
            try:
                ok, detail = probe()
            except Exception as e:                       # one probe going wrong is that probe failing
                ok, detail = False, f"the probe went wrong: {type(e).__name__}: {e}"
            report.results.append(ProbeResult(name, ok, detail))
    finally:
        shutil.rmtree(canary_dir, ignore_errors=True)
        for ws in prober.workspaces:
            shutil.rmtree(ws, ignore_errors=True)
    return report


def probe_plugin(plugin_dir: str | os.PathLike, backend: str, *, data_dir: str | os.PathLike,
                 workspace_root: str | os.PathLike | None = None, sdk_path: str | os.PathLike | None = None,
                 python: str | None = None, permissions: list[dict] | None = None,
                 settings: dict | None = None, **client_args: Any) -> ProbeReport:
    """Start the plugin's program as the code runner does, with a fresh AICONSOLE_PROBE_SECRET
    in its environment (and in this process's, while the probes run), and run the probes
    through `backend`. Workspaces go in `workspace_root` (default: a folder in `data_dir`)."""
    env = probe_env()
    secret = env[SECRET_VAR]
    before = os.environ.get(SECRET_VAR)
    os.environ[SECRET_VAR] = secret
    root = Path(workspace_root) if workspace_root else Path(data_dir) / "probes"
    made_root = not root.exists()
    client: ProgramClient | None = None
    try:
        extra = {**client_args.pop("extra_env", {}), **env}
        client = ProgramClient(plugin_dir, data_dir=data_dir, extra_env=extra, sdk_path=sdk_path, python=python,
                               **client_args)
        client.initialize(permissions=permissions, settings=settings)
        root.mkdir(parents=True, exist_ok=True)
        return run_probes(client, backend, workspace_root=root)
    except (PluginStartError, HandshakeError) as e:
        return ProbeReport(backend, [ProbeResult(n, False, f"the program didn't start: {e}") for n in NAMES])
    finally:
        if client is not None:
            client.close()
        if before is None:
            os.environ.pop(SECRET_VAR, None)
        else:
            os.environ[SECRET_VAR] = before
        if made_root:
            shutil.rmtree(root, ignore_errors=True)
