"""The app's side of the protocol: start a plugin's program and talk to it.

`ProgramClient` starts a plugin's program exactly as the app does
(docs/plugin-protocol.md section 2), does the handshake as the app, and sends
it requests. The code runner uses it to drive sandbox-backend plugins; the test
harness and `python3 -m aiconsole_plugin check` use it to drive any plugin.

    with ProgramClient(folder, data_dir=storage) as client:
        client.initialize()
        state = client.backend_state("my-box")
"""
from __future__ import annotations

import os
import signal
import subprocess
import sys
import threading
import time
from collections.abc import Callable, Mapping
from pathlib import Path
from typing import Any, NoReturn

from . import manifest as manifest_mod
from . import spec
from .protocol import CallTimeout, Connection, Disconnected, PluginError, RpcError

SDK_PATH = Path(__file__).resolve().parent.parent      # the folder with aiconsole_plugin in it


class PluginStartError(RuntimeError):
    """The program can't be started (no program, a missing file, outside the plugin's folder …)."""


class HandshakeError(RuntimeError):
    """The handshake failed: the program is stopped."""


def default_request_handler(method: str, params: Any) -> Any:
    """What the client answers a program's request with when it was given no handler."""
    raise RpcError(spec.METHOD_NOT_FOUND, f"unknown method {method}")


def expand(text: str, plugin_dir: Path, data_dir: Path) -> str:
    """${PLUGIN_DIR}, ${PLUGIN_DATA} and ${HOME} in a program's command or args."""
    return (text.replace("${PLUGIN_DIR}", str(plugin_dir)).replace("${PLUGIN_DATA}", str(data_dir))
            .replace("${HOME}", str(Path.home())))


def resolve_command(program: Mapping[str, Any], plugin_dir: Path, data_dir: Path,
                    python: str | None = None) -> tuple[list[str], bool]:
    """(the command line, whether it is the app's Python) for a manifest's `program`.
    `command` is `python3` (the app's own Python), an absolute path, or a path relative to the
    plugin's folder that stays inside it."""
    command = program.get("command")
    args = program.get("args", [])
    if not isinstance(command, str) or not command.strip():
        raise PluginStartError("its program has no command")
    if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
        raise PluginStartError("its program's args are a list of text")
    command = command.strip()
    is_python = command == "python3"
    if is_python:
        exe = python or sys.executable
    else:
        expanded = expand(command, plugin_dir, data_dir)
        if os.path.isabs(expanded):
            exe = expanded
        else:
            exe = str(plugin_dir / expanded)
            real, root = os.path.realpath(exe), os.path.realpath(plugin_dir)
            if not real.startswith(root + os.sep):
                raise PluginStartError(f"its program {command} is outside the plugin's folder")
        if not os.path.isfile(exe):
            raise PluginStartError(f"its program {command} is not there ({exe})")
        if not os.access(exe, os.X_OK):
            raise PluginStartError(f"its program {command} can't be run (it isn't executable)")
    return [exe, *(expand(a, plugin_dir, data_dir) for a in args)], is_python


def program_environment(plugin_id: str, plugin_dir: Path, data_dir: Path, *, is_python: bool,
                        sdk_path: Path = SDK_PATH, extra: Mapping[str, str] | None = None) -> dict[str, str]:
    """The only variables a plugin's program gets (section 2), plus `extra`."""
    env = {
        "PATH": os.pathsep.join(spec.SYSTEM_PATH),
        "HOME": str(Path.home()),
        "LANG": os.environ.get("LANG") or "en_US.UTF-8",
        "TMPDIR": str(data_dir / "tmp"),
        "AICONSOLE_PLUGIN_ID": plugin_id,
        "AICONSOLE_PLUGIN_DIR": str(plugin_dir),
        "AICONSOLE_PLUGIN_DATA": str(data_dir),
        "AICONSOLE_API": spec.SDK_API,
    }
    if is_python:
        env["PYTHONPATH"] = str(sdk_path)
        env["PYTHONUNBUFFERED"] = "1"
        env["PYTHONDONTWRITEBYTECODE"] = "1"     # the plugin's folder is pinned: no __pycache__ in it
    env.update(extra or {})
    return env


class _Log:
    """A program's log (its stderr, and what it wrote to stdout that wasn't a message): the
    last `limit` bytes are kept."""

    def __init__(self, path: Path, limit: int = spec.LOG_LIMIT):
        self.path = path
        self._limit = limit
        self._lock = threading.Lock()
        path.parent.mkdir(parents=True, exist_ok=True)
        self._file = open(path, "ab")
        self._size = self._file.tell()

    def write(self, data: bytes) -> None:
        with self._lock:
            if self._file.closed:
                return
            self._file.write(data)
            self._file.flush()
            self._size += len(data)
            if self._size > self._limit + self._limit // 4:
                self._trim()

    def _trim(self) -> None:
        self._file.close()
        data = self.path.read_bytes()[-self._limit:]
        cut = data.find(b"\n")
        data = data[cut + 1:] if 0 <= cut < len(data) - 1 else data
        tmp = self.path.with_name(self.path.name + ".trim")
        tmp.write_bytes(data)
        os.replace(tmp, self.path)
        self._file = open(self.path, "ab")
        self._size = len(data)

    def close(self) -> None:
        with self._lock:
            self._file.close()


class ProgramClient:
    """A plugin's program, started and spoken to as the app does.

    `plugin_dir`: the plugin's folder (with plugin.json). `data_dir`: its storage
    (plugin-data/<id>): its TMPDIR and its log (`<data_dir>/log`) are there. `extra_env`:
    variables added to the program's environment. `sdk_path`: the folder put on PYTHONPATH for
    a `python3` program (this library's). `python`: the Python that `python3` means (this one).
    `on_request(method, params)`: answers the program's requests to the app (raise RpcError for
    an error; by default every one is -32601). `on_notification(method, params)`: its
    notifications (`log`, `backend/output` …), called on the thread that reads its messages, in
    order and before anything after them is handled (a run's output comes before its result):
    keep it quick, and don't send requests from it. The program starts at once."""

    def __init__(self, plugin_dir: str | os.PathLike, *, data_dir: str | os.PathLike,
                 extra_env: Mapping[str, str] | None = None, sdk_path: str | os.PathLike | None = None,
                 python: str | None = None,
                 on_request: Callable[[str, Any], Any] | None = None,
                 on_notification: Callable[[str, Any], None] | None = None):
        self.dir = Path(plugin_dir).resolve()
        self.data_dir = Path(data_dir).resolve()
        try:
            self.manifest = manifest_mod.load(self.dir)
        except (OSError, ValueError) as e:
            raise PluginStartError(f"can't read {self.dir / 'plugin.json'}: {e}") from e
        self.id = str(self.manifest.get("id", ""))
        program = self.manifest.get("program")
        if not isinstance(program, dict):
            raise PluginStartError(f"{self.id or self.dir.name} has no program")
        self.data_dir.mkdir(parents=True, exist_ok=True)
        (self.data_dir / "tmp").mkdir(exist_ok=True)
        self.argv, is_python = resolve_command(program, self.dir, self.data_dir, python)
        self.env = program_environment(self.id, self.dir, self.data_dir, is_python=is_python,
                                       sdk_path=Path(sdk_path) if sdk_path else SDK_PATH, extra=extra_env)
        self.api: str | None = None          # after initialize(): what the program chose
        self.events: list[str] = []
        self.exit_code: int | None = None
        self.log = _Log(self.data_dir / "log")
        self._on_request = on_request or default_request_handler
        self._on_notification = on_notification or (lambda method, params: None)
        try:
            self.process = subprocess.Popen(self.argv, cwd=self.dir, env=self.env, stdin=subprocess.PIPE,
                                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                            start_new_session=True)
        except OSError as e:
            self.log.close()
            raise PluginStartError(f"could not start {self.argv[0]}: {e}") from e
        self._stderr = threading.Thread(target=self._read_stderr, name="plugin-stderr", daemon=True)
        self._stderr.start()
        self._conn = Connection(self.process.stdout, self.process.stdin, on_request=self._on_request,
                                on_notification=lambda method, params: None,
                                note_now=self._on_notification, on_junk=self._junk,
                                answer_invalid=False, fatal_overlong=True, remote_error=PluginError,
                                end_reason=self._ended)
        self._reader = self._conn.serve_in_background(on_end=self._after_end)

    # ---- the process ----------------------------------------------------------------------------

    def _read_stderr(self) -> None:
        for line in iter(self.process.stderr.readline, b""):
            self.log.write(line)

    def _junk(self, line: bytes, why: str) -> None:
        self.log.write(f"[stdout, ignored: {why}] ".encode() + line.rstrip(b"\n") + b"\n")

    def _ended(self) -> str:
        try:
            code = self.process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            return "the program closed its stdout"
        return f"the program ended (exit code {code})"

    def _after_end(self, reason: str) -> None:
        if reason.startswith("protocol error"):
            self.log.write(f"[the app] {reason}: the program is stopped\n".encode())
            self.kill()

    @property
    def alive(self) -> bool:
        return self.process.poll() is None and not self._conn.closed

    @property
    def close_reason(self) -> str:
        """Why the connection ended ("" while it is up)."""
        return self._conn.close_reason

    def kill(self) -> None:
        """Stop the program now (and anything in its process group)."""
        if self.process.poll() is None:
            try:
                os.killpg(self.process.pid, signal.SIGKILL)
            except OSError:
                self.process.kill()
        self.exit_code = self.process.wait()
        self._conn.close("the program was stopped")

    def close(self, grace: float = spec.STOP_GRACE) -> int | None:
        """Stop the program as the app does: `shutdown`, close its stdin, and kill it if it is
        still there `grace` seconds later. Returns its exit code."""
        deadline = time.monotonic() + grace
        if self.process.poll() is None and not self._conn.closed:
            try:
                self._conn.request("shutdown", None, timeout=grace)
            except (RpcError, CallTimeout, Disconnected):
                pass
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            self.exit_code = self.process.wait(timeout=max(0.0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            self.kill()
        self._conn.close("the program was stopped")
        self._reader.join(timeout=2)
        self._stderr.join(timeout=2)
        for pipe in (self.process.stdout, self.process.stderr):
            try:
                pipe.close()
            except OSError:
                pass
        self.log.close()
        return self.exit_code

    def __enter__(self) -> "ProgramClient":
        return self

    def __exit__(self, *exc: Any) -> None:
        self.close()

    # ---- messages -------------------------------------------------------------------------------

    def request(self, method: str, params: Any = None, timeout: float | None = spec.REQUEST_TIMEOUT) -> Any:
        """Send a request and wait for its answer. Raises PluginError for an error answer,
        CallTimeout, or Disconnected if the program is gone (at once, if it already was)."""
        return self._conn.request(method, params, timeout)

    def notify(self, method: str, params: Any = None) -> None:
        """Send a notification (`event`, `settings/changed`, `panel/close` …)."""
        self._conn.notify(method, params)

    def initialize(self, *, permissions: list[dict] | None = None, settings: dict | None = None,
                   kinds: Mapping[str, list[int]] | None = None, events: list[str] | None = None,
                   widgets: Mapping[str, int] | None = None, apis: tuple[str, ...] | list[str] = spec.APIS,
                   app_version: str = spec.APP_VERSION, timeout: float = spec.REQUEST_TIMEOUT) -> dict:
        """The handshake, as the app does it. Defaults: the permissions the manifest asks for,
        its settings' defaults, and everything this app offers. Raises HandshakeError (and the
        program is stopped) if it fails: no answer, an error, an API not offered, or an event
        not offered or not allowed by the permissions."""
        permissions = list(self.manifest.get("permissions", [])) if permissions is None else list(permissions)
        offered_events = list(spec.EVENTS) if events is None else list(events)
        params = {
            "app": app_version,
            "api": list(apis),
            "kinds": dict(kinds) if kinds is not None else {k: [v] for k, v in spec.KINDS_0_2.items()},
            "widgets": dict(widgets) if widgets is not None else dict(spec.WIDGETS),
            "events": offered_events,
            "permissions": permissions,
            "plugin": {"id": self.id, "dir": str(self.dir), "data": str(self.data_dir)},
            "settings": manifest_mod.settings_defaults(self.manifest) if settings is None else dict(settings),
        }
        try:
            result = self.request("initialize", params, timeout)
        except (PluginError, CallTimeout, Disconnected) as e:
            self._fail(f"the handshake failed: {e}")
        if not isinstance(result, dict):
            self._fail("the handshake failed: its answer is not an object")
        api, chosen = result.get("api"), result.get("events", [])
        if api not in params["api"]:
            self._fail(f"the handshake failed: it chose plugin API {api}, which this app doesn't offer")
        if not isinstance(chosen, list) or not all(isinstance(e, str) for e in chosen):
            self._fail("the handshake failed: its events are not a list of names")
        allowed = spec.allowed_events(permissions)
        for e in chosen:
            if e not in offered_events:
                self._fail(f"the handshake failed: it asked for the event {e}, which wasn't offered")
            if e not in allowed:
                self._fail(f"the handshake failed: it asked for the event {e}, which needs the "
                           f"{spec.EVENTS[e]} permission")
        self.api, self.events = api, list(chosen)
        return result

    def _fail(self, why: str) -> NoReturn:
        self.log.write(f"[the app] {why}\n".encode())
        self.kill()
        raise HandshakeError(why)

    # ---- sandbox backends -------------------------------------------------------------------------

    def backend_state(self, backend: str, timeout: float = spec.REQUEST_TIMEOUT) -> dict:
        """`backend/state`: {"state": "ready"} or {"state", "why"}."""
        return self.request("backend/state", {"backend": backend}, timeout)

    def backend_run(self, params: dict, timeout: float | None = None) -> dict:
        """`backend/run` with these params; waits for the run's own time limit plus 30 s unless
        `timeout` is given. Output it sends while running comes as `backend/output`."""
        if timeout is None:
            limit = params.get("timeout")
            limit = limit if isinstance(limit, (int, float)) and not isinstance(limit, bool) and limit > 0 else 60
            timeout = float(limit) + spec.BACKEND_GRACE
        return self.request("backend/run", params, timeout)
