"""A test harness for plugins: start one as the app does and drive it from a test.

    from aiconsole_plugin.harness import PluginHarness

    with PluginHarness("path/to/plugin") as h:
        h.app.respond("chat/messages", {"messages": [{"role": "user", "text": "hi"}]})
        content = h.open_panel("functions")
        assert content["type"] == "column"
        assert h.run_command("triage", "main.exe") == {"draft": "..."}
        h.send_event("chat.turn_done", {"tool_calls": 2})
        params = h.app.wait_for("panel/update")

The program runs as a real process, started by `ProgramClient` exactly as the
app starts it. Its requests to the app are answered by a `FakeApp` (an app with
no chats and no files, unless told otherwise) that records every one, and
refuses those needing a permission the plugin wasn't given, as the app does.
"""
from __future__ import annotations

import base64
import os
import shutil
import tempfile
import threading
import time
from collections.abc import Callable
from pathlib import Path
from typing import Any

from . import manifest as manifest_mod
from . import spec
from .client import ProgramClient
from .probes import ProbeReport, probe_plugin
from .protocol import RpcError

Answer = Any            # a result, an RpcError to answer with, or a callable(params) giving either


def _written_size(params: dict) -> dict:
    if isinstance(params.get("text"), str):
        return {"size": len(params["text"].encode("utf-8"))}
    return {"size": len(base64.b64decode(params.get("base64", "")))}


# What an app with no chats and no files answers.
EMPTY_APP: dict[str, Answer] = {
    "ui/notify": {},
    "panel/update": {},
    "chat/list": {"chats": []},
    "chat/messages": RpcError(spec.NOT_FOUND, "no such chat"),
    "chat/draft": {},
    "chat/note": {},
    "chat/send": {},
    "workspace/list": RpcError(spec.NOT_FOUND, "no such chat"),
    "workspace/read": RpcError(spec.NOT_FOUND, "no such file"),
    "workspace/write": _written_size,
    "app/check": {"up": False, "how": ""},
    "app/start": {"started": False},
    "app/open": {"opened": False},
}

# The permission each request needs ("app": the `app` permission named by params["app"]).
NEEDS = {"chat/list": "chat.read", "chat/messages": "chat.read", "chat/draft": "chat.write",
         "chat/note": "chat.write", "chat/send": "chat.send", "workspace/list": "workspace",
         "workspace/read": "workspace", "workspace/write": "workspace", "app/check": "app", "app/start": "app"}


class FakeApp:
    """Answers a plugin's requests as the app would, and records them (and its notifications).

    `respond(method, answer)` sets the answer to a request: a result, an RpcError to answer
    with, or a callable(params) returning (or raising) either. `calls` and `notifications`
    are (method, params) in the order they came."""

    def __init__(self, permissions: list[dict] | None = None, answers: dict[str, Answer] | None = None):
        self.permissions = list(permissions or [])
        self.calls: list[tuple[str, Any]] = []
        self.notifications: list[tuple[str, Any]] = []
        self._answers: dict[str, Answer] = {**EMPTY_APP, **(answers or {})}
        self._changed = threading.Condition()

    def respond(self, method: str, answer: Answer) -> None:
        self._answers[method] = answer

    def _allowed(self, method: str, params: dict) -> str:
        """The permission a request needs that the plugin doesn't have ("" if none)."""
        needs = NEEDS.get(method)
        if not needs:
            return ""
        if needs == "app":
            wanted = params.get("app")
            ok = any(p.get("kind") == "app" and p.get("id") == wanted for p in self.permissions)
            return "" if ok else f"app:{wanted}"
        return "" if any(p.get("kind") == needs for p in self.permissions) else needs

    def handle_request(self, method: str, params: Any) -> Any:
        """ProgramClient's on_request."""
        with self._changed:
            self.calls.append((method, params))
            self._changed.notify_all()
        p = params if isinstance(params, dict) else {}
        if missing := self._allowed(method, p):
            raise RpcError(spec.NOT_ALLOWED, f"{method} needs the {missing} permission", {"permission": missing})
        if method not in self._answers:
            raise RpcError(spec.METHOD_NOT_FOUND, f"unknown method {method}")
        answer = self._answers[method]
        if callable(answer) and not isinstance(answer, RpcError):
            answer = answer(p)
        if isinstance(answer, RpcError):
            raise answer
        return answer

    def handle_notification(self, method: str, params: Any) -> None:
        """ProgramClient's on_notification."""
        with self._changed:
            self.notifications.append((method, params))
            self._changed.notify_all()

    def calls_to(self, method: str) -> list[Any]:
        """The params of each request to `method` so far."""
        with self._changed:
            return [p for m, p in self.calls if m == method]

    def _wait(self, source: list[tuple[str, Any]], method: str, count: int, timeout: float) -> Any:
        deadline = time.monotonic() + timeout
        with self._changed:
            while True:
                found = [p for m, p in source if m == method]
                if len(found) >= count:
                    return found[count - 1]
                left = deadline - time.monotonic()
                if left <= 0:
                    raise TimeoutError(f"{method} didn't come in {timeout:g} s (it came {len(found)} times)")
                self._changed.wait(left)

    def wait_for(self, method: str, count: int = 1, timeout: float = 10.0) -> Any:
        """Wait until the plugin has made its `count`th request to `method`: its params."""
        return self._wait(self.calls, method, count, timeout)

    def wait_for_notification(self, method: str, count: int = 1, timeout: float = 10.0) -> Any:
        """Wait for the plugin's `count`th notification `method` (log, backend/output): its params."""
        return self._wait(self.notifications, method, count, timeout)


class PluginHarness:
    """A plugin's program started as the app starts it, with a FakeApp to talk to.

    `permissions`: what it is given (default: all it asks for). `settings`: its settings
    (default: their defaults). `events`: those offered (default: all). `data_dir`: its storage
    (default: a temp folder, removed by close()). Other keyword arguments go to ProgramClient
    (extra_env, sdk_path, python)."""

    def __init__(self, plugin_dir: str | os.PathLike, *, permissions: list[dict] | None = None,
                 settings: dict | None = None, events: list[str] | None = None,
                 data_dir: str | os.PathLike | None = None, app: FakeApp | None = None, **client_args: Any):
        self.dir = Path(plugin_dir).resolve()
        self.manifest = manifest_mod.load(self.dir)
        self.permissions = list(self.manifest.get("permissions", [])) if permissions is None else list(permissions)
        self.settings = settings
        self.events = events
        self._own_data = data_dir is None
        self.data_dir = Path(tempfile.mkdtemp(prefix="aiconsole-plugin-test-")) if data_dir is None else Path(data_dir)
        self.app = app or FakeApp(self.permissions)
        self.app.permissions = self.permissions
        self._client_args = client_args
        self.client: ProgramClient | None = None
        self.handshake: dict = {}

    # ---- starting and stopping ------------------------------------------------------------------

    def start(self) -> dict:
        """Start the program and do the handshake: its answer."""
        self.client = ProgramClient(self.dir, data_dir=self.data_dir, on_request=self.app.handle_request,
                                    on_notification=self.app.handle_notification, **self._client_args)
        self.handshake = self.client.initialize(permissions=self.permissions, settings=self.settings,
                                                events=self.events)
        return self.handshake

    def close(self) -> int | None:
        """Stop the program as the app does: its exit code."""
        code = self.client.close() if self.client is not None else None
        if self._own_data:
            shutil.rmtree(self.data_dir, ignore_errors=True)
        return code

    def __enter__(self) -> "PluginHarness":
        self.start()
        return self

    def __exit__(self, *exc: Any) -> None:
        self.close()

    def log_text(self) -> str:
        """The program's log so far (its stderr)."""
        path = self.data_dir / "log"
        return path.read_text(errors="replace") if path.exists() else ""

    # ---- the app's side -------------------------------------------------------------------------

    def call(self, method: str, params: Any = None, timeout: float | None = spec.REQUEST_TIMEOUT) -> Any:
        """Any request to the program (PluginError for an error answer)."""
        if self.client is None:
            raise RuntimeError("start() the harness first")
        return self.client.request(method, params, timeout)

    def notify(self, method: str, params: Any = None) -> None:
        if self.client is None:
            raise RuntimeError("start() the harness first")
        self.client.notify(method, params)

    def open_panel(self, panel: str, chat: str = "chat-1") -> dict:
        """`panel/open`: the panel's content."""
        return self.call("panel/open", {"panel": panel, "chat": chat})["content"]

    def close_panel(self, panel: str, chat: str = "chat-1") -> None:
        self.notify("panel/close", {"panel": panel, "chat": chat})

    def panel_action(self, panel: str, action: str, value: Any = None, form: dict | None = None,
                     chat: str = "chat-1") -> dict:
        """`panel/action`: {"content": …} or {}."""
        params: dict[str, Any] = {"panel": panel, "chat": chat, "action": action, "value": value}
        if form is not None:
            params["form"] = form
        return self.call("panel/action", params)

    def run_command(self, command: str, args: str = "", chat: str = "chat-1") -> dict:
        """`command/run`: its outcome."""
        return self.call("command/run", {"command": command, "chat": chat, "args": args})

    def run_file_action(self, action: str, path: str, name: str | None = None, chat: str = "chat-1") -> dict:
        """`file-action/run`: its outcome."""
        return self.call("file-action/run", {"action": action, "chat": chat,
                                             "file": {"name": name or Path(path).name, "path": path}})

    def send_event(self, name: str, data: dict | None = None, chat: str = "chat-1") -> None:
        """An `event` notification (sent whether or not the plugin subscribed, to test that too)."""
        self.notify("event", {"name": name, "chat": chat, "data": data or {}})

    def change_settings(self, settings: dict) -> None:
        """`settings/changed` with these values."""
        self.notify("settings/changed", {"settings": settings})

    def backend_state(self, backend: str) -> dict:
        return self.client.backend_state(backend)

    def backend_run(self, backend: str, *, wait: float | None = None, **params: Any) -> dict:
        """`backend/run` with these params (backend added; `timeout` is the run's own). `wait`:
        how long to wait for the answer (default: the run's timeout plus 30 s)."""
        return self.client.backend_run({"backend": backend, **params}, timeout=wait)

    def probe(self, backend: str, workspace_root: str | os.PathLike | None = None) -> ProbeReport:
        """Run the backend probes: in a program of their own, started with the probe's secret."""
        data = self.data_dir / "probe-data"
        try:
            return probe_plugin(self.dir, backend, data_dir=data, workspace_root=workspace_root,
                                permissions=self.permissions, settings=self.settings, **self._client_args)
        finally:
            shutil.rmtree(data, ignore_errors=True)

    def wait_until(self, condition: Callable[[], bool], timeout: float = 10.0) -> bool:
        """Poll `condition` until it holds (True) or `timeout` passes (False)."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if condition():
                return True
            time.sleep(0.05)
        return condition()
