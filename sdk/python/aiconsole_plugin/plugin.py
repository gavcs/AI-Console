"""The plugin's side of the protocol: `Plugin` (docs/plugin-protocol.md sections 3 to 7).

    from aiconsole_plugin import Plugin, outcome, ui

    plugin = Plugin()

    @plugin.command("hello")
    def hello(run):
        return outcome.show(f"Hello from {plugin.id}: {run.args}")

    plugin.run()

`Plugin()` reads the plugin's manifest, takes over stdin and stdout for the
protocol (so a stray print() goes to the log, never into the protocol), and
`run()` answers the app until the app stops the program.
"""
from __future__ import annotations

import base64
import os
import sys
import threading
import traceback
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, BinaryIO, TypeVar

from . import manifest as manifest_mod
from . import outcome, spec, ui
from .backend import Backend, BackendState, RunRequest, RunResult
from .protocol import AppError, Connection, Reply, RpcError

F = TypeVar("F", bound=Callable[..., Any])


# ---- what handlers are given ------------------------------------------------------------------

@dataclass(frozen=True)
class CommandRun:
    """`command/run`: a command with `"run": true` was used in a chat."""
    command: str
    chat: str
    args: str                        # the text after the command


@dataclass(frozen=True)
class FileRef:
    name: str
    path: str                        # in the workspace, or the attached file's path


@dataclass(frozen=True)
class FileActionRun:
    """`file-action/run`: a file action with `"run": true` was chosen for a file."""
    action: str
    chat: str
    file: FileRef


@dataclass(frozen=True)
class PanelOpen:
    """`panel/open`: one of the plugin's panels is shown in a chat."""
    panel: str
    chat: str


@dataclass(frozen=True)
class PanelAction:
    """`panel/action`: an item, a button or a form's submit was clicked in a panel."""
    panel: str
    chat: str
    action: str
    value: Any = None                # the item's id, or the button's value
    form: dict = field(default_factory=dict)   # the form's field values, if it was a form


@dataclass(frozen=True)
class Event:
    """An `event` the plugin subscribed to (section 6)."""
    name: str
    chat: str
    data: dict


@dataclass(frozen=True)
class WorkspaceFile:
    """What `workspace/read` gave: the bytes read, as text if the app sent text."""
    data: bytes
    size: int                        # the whole file's size
    text: str | None = None


# ---- the plugin -------------------------------------------------------------------------------

def _folder(given: str | os.PathLike | None) -> Path:
    """The plugin's folder: given, or the app's AICONSOLE_PLUGIN_DIR, or the main script's."""
    if given is not None:
        return Path(given).resolve()
    if os.environ.get("AICONSOLE_PLUGIN_DIR"):
        return Path(os.environ["AICONSOLE_PLUGIN_DIR"]).resolve()
    return Path(sys.argv[0]).resolve().parent if sys.argv and sys.argv[0] else Path.cwd()


def _params(params: Any) -> dict:
    if params is None:
        return {}
    if not isinstance(params, dict):
        raise RpcError(spec.INVALID_PARAMS, "params are an object")
    return params


def _text(params: dict, key: str, required: bool = True) -> str:
    value = params.get(key)
    if value is None and not required:
        return ""
    if not isinstance(value, str) or (required and not value):
        raise RpcError(spec.INVALID_PARAMS, f"{key} is text" + (" and is needed" if required else ""))
    return value


class Plugin:
    """A plugin's program. Make one, register handlers with its decorators, then call run().

    Attributes: `id`, `dir` (the plugin's folder), `manifest` (its plugin.json), `settings`
    (the values of its settings, kept up to date), `permissions` (those you allowed it),
    `events` (those the app will send), `app_version`, `api`, `data_dir`."""

    def __init__(self, folder: str | os.PathLike | None = None, *, max_workers: int = 32):
        self.dir = _folder(folder)
        try:
            self.manifest = manifest_mod.load(self.dir)
        except (OSError, ValueError) as e:
            raise RuntimeError(f"can't read the plugin's manifest in {self.dir}: {e}") from e
        self.id: str = str(self.manifest.get("id", ""))
        self.settings: dict = manifest_mod.settings_defaults(self.manifest)
        self.permissions: list[dict] = []
        self.events: list[str] = []
        self.app_version = ""
        self.api = ""
        self.offered: dict = {}          # the initialize params, as sent
        data = os.environ.get("AICONSOLE_PLUGIN_DATA")
        self._data_dir: Path | None = Path(data) if data else None
        self._max_workers = max_workers

        self._commands: dict[str, Callable[[CommandRun], Any]] = {}
        self._file_actions: dict[str, Callable[[FileActionRun], Any]] = {}
        self._panels: dict[str, Callable[[PanelOpen], Any]] = {}
        self._panel_closed: dict[str, Callable[[PanelOpen], Any]] = {}
        self._actions: dict[tuple[str, str | None], Callable[[PanelAction], Any]] = {}
        self._event_handlers: dict[str, list[Callable[[Event], Any]]] = {}
        self._settings_handlers: list[Callable[[dict], Any]] = []
        self._ready_handlers: list[Callable[[], Any]] = []
        self._shutdown_handlers: list[Callable[[], Any]] = []
        self._backends: dict[str, Backend] = {}

        self._conn: Connection | None = None
        self._initialized = threading.Event()
        self._stopped = threading.Event()
        self._lock = threading.Lock()
        self._open: set[tuple[str, str]] = set()
        self._in, self._out = self._take_stdio()

    # ---- stdio ----------------------------------------------------------------------------------

    @staticmethod
    def _take_stdio() -> tuple[BinaryIO, BinaryIO]:
        """The protocol's streams: private copies of stdin and stdout. Afterwards anything
        written to stdout (print(), a C library, a program it starts) goes to stderr (the log),
        and stdin reads nothing, so neither can break the protocol."""
        for stream in (sys.stdout, sys.stderr):
            try:
                stream.flush()
            except (AttributeError, OSError, ValueError):
                pass
        protocol_in, protocol_out = os.dup(0), os.dup(1)      # not inherited by programs it starts
        os.dup2(2, 1)
        null = os.open(os.devnull, os.O_RDONLY)
        os.dup2(null, 0)
        os.close(null)
        try:
            sys.stdout.reconfigure(line_buffering=True)        # its prints reach the log as they happen
        except (AttributeError, ValueError):
            pass
        return os.fdopen(protocol_in, "rb"), os.fdopen(protocol_out, "wb")

    # ---- what it is -----------------------------------------------------------------------------

    @property
    def data_dir(self) -> Path:
        """The plugin's own storage folder (plugin-data/<id>), the only place it should write."""
        if self._data_dir is None:
            raise RuntimeError("the plugin's storage folder is known once the app has started it "
                               "(AICONSOLE_PLUGIN_DATA, or initialize)")
        return self._data_dir

    @property
    def open_panels(self) -> set[tuple[str, str]]:
        """(panel, chat) for each of its panels open now."""
        with self._lock:
            return set(self._open)

    def _declared(self, kind: str, cid: str) -> dict:
        for c in manifest_mod.contributions(self.manifest, kind):
            if c.get("id") == cid:
                return c
        raise ValueError(f"plugin.json has no {kind} {cid!r}: declare it there first")

    # ---- registering handlers ---------------------------------------------------------------------

    def command(self, command_id: str) -> Callable[[F], F]:
        """Handle a command with `"run": true`: fn(CommandRun) returns an outcome or None."""
        if self._declared("command", command_id).get("run") is not True:
            raise ValueError(f'command {command_id!r} has no "run": true in plugin.json, so the app '
                             "sends its prompt rather than asking the program")
        return self._register(self._commands, command_id)

    def file_action(self, action_id: str) -> Callable[[F], F]:
        """Handle a file action with `"run": true`: fn(FileActionRun) returns an outcome or None."""
        if self._declared("file-action", action_id).get("run") is not True:
            raise ValueError(f'file action {action_id!r} has no "run": true in plugin.json')
        return self._register(self._file_actions, action_id)

    def panel(self, panel_id: str) -> Callable[[F], F]:
        """Fill a panel when it opens: fn(PanelOpen) returns its content (a widget from `ui`)."""
        self._declared("panel", panel_id)
        return self._register(self._panels, panel_id)

    def panel_closed(self, panel_id: str) -> Callable[[F], F]:
        """Be told a panel was closed in a chat: fn(PanelOpen)."""
        self._declared("panel", panel_id)
        return self._register(self._panel_closed, panel_id)

    def action(self, panel_id: str, action: str | None = None) -> Callable[[F], F]:
        """Handle clicks in a panel: fn(PanelAction) returns new content for the panel, or None
        to leave it. With no `action`, it handles the panel's actions no other handler has."""
        self._declared("panel", panel_id)
        return self._register(self._actions, (panel_id, action))

    def on(self, event: str) -> Callable[[F], F]:
        """Subscribe to an event (section 6): fn(Event). The event's permission is needed."""
        if event not in spec.EVENTS:
            raise ValueError(f"there is no event {event!r}: the events are {', '.join(spec.EVENTS)}")

        def register(fn: F) -> F:
            self._event_handlers.setdefault(event, []).append(fn)
            return fn
        return register

    def on_settings(self, fn: F) -> F:
        """Be told the settings changed: fn(settings). `plugin.settings` is already updated."""
        self._settings_handlers.append(fn)
        return fn

    def on_ready(self, fn: F) -> F:
        """Run fn() once the handshake is done, on a thread of its own, so it may keep going (a
        loop that updates a panel, say). The app can be called from here on."""
        self._ready_handlers.append(fn)
        return fn

    def on_shutdown(self, fn: F) -> F:
        """Run fn() when the app stops the program (or goes away). Keep it short: the app kills
        the program 3 seconds after asking it to stop."""
        self._shutdown_handlers.append(fn)
        return fn

    def backend(self, backend_id: str) -> Callable[[Any], Any]:
        """Register a sandbox backend: decorate a Backend subclass (made with no arguments) or
        pass an instance: `plugin.backend("my-box")(MyBox())`."""
        self._declared("sandbox-backend", backend_id)

        def register(thing: Any) -> Any:
            instance = thing() if isinstance(thing, type) else thing
            if not isinstance(instance, Backend):
                raise TypeError("a backend is a subclass (or an instance) of aiconsole_plugin.Backend")
            if backend_id in self._backends:
                raise ValueError(f"backend {backend_id!r} is registered twice")
            self._backends[backend_id] = instance
            return thing
        return register

    @staticmethod
    def _register(table: dict, key: Any) -> Callable[[F], F]:
        def register(fn: F) -> F:
            if key in table:
                raise ValueError(f"{key!r} has a handler already")
            table[key] = fn
            return fn
        return register

    # ---- running --------------------------------------------------------------------------------

    def run(self) -> None:
        """Answer the app until it stops the program (or goes away)."""
        if self._conn is not None:
            raise RuntimeError("run() is called once")
        self._conn = Connection(self._in, self._out, on_request=self._on_request,
                                on_notification=self._on_notification, note_now=self._note_now,
                                on_junk=self._junk, answer_invalid=True, fatal_overlong=False,
                                remote_error=AppError, max_workers=self._max_workers)
        try:
            self._conn.serve()
        except KeyboardInterrupt:
            pass
        finally:
            self._conn.close("the program is stopping")
            self._stop()

    @staticmethod
    def _junk(line: bytes, why: str) -> None:
        print(f"aiconsole_plugin: ignored a line from the app ({why}): {line[:120]!r}", file=sys.stderr)

    def _stop(self) -> None:
        if self._stopped.is_set():
            return
        self._stopped.set()
        for fn in self._shutdown_handlers:
            try:
                fn()
            except Exception:
                traceback.print_exc(file=sys.stderr)

    # ---- the app's requests ---------------------------------------------------------------------

    def _on_request(self, method: str, params: Any) -> Any:
        if method == "initialize":
            return self._initialize(_params(params))
        if not self._initialized.is_set():
            raise RpcError(spec.INVALID_REQUEST, f"{method} before initialize: initialize comes first")
        handler = {
            "shutdown": self._shutdown,
            "panel/open": self._panel_open,
            "panel/action": self._panel_action,
            "command/run": self._command_run,
            "file-action/run": self._file_action_run,
            "backend/state": self._backend_state,
            "backend/run": self._backend_run,
        }.get(method)
        if handler is None:
            raise RpcError(spec.METHOD_NOT_FOUND, f"unknown method {method}")
        return handler(_params(params))

    def _initialize(self, p: dict) -> Reply:
        if self._initialized.is_set():
            raise RpcError(spec.INVALID_REQUEST, "initialize comes once")
        offered = p.get("api") if isinstance(p.get("api"), list) else []
        wanted = str(self.manifest.get("api", spec.SDK_API))
        if wanted != spec.SDK_API:
            raise RpcError(spec.INVALID_PARAMS, f"plugin.json says plugin API {wanted}; this library "
                                                f"speaks {spec.SDK_API}")
        if wanted not in offered:
            raise RpcError(spec.INVALID_PARAMS, f"the plugin needs plugin API {wanted}; the app offers "
                                                f"{', '.join(map(str, offered)) or 'none'}")
        permissions = [x for x in p.get("permissions", []) if isinstance(x, dict)] \
            if isinstance(p.get("permissions"), list) else []
        offered_events = [e for e in p.get("events", []) if isinstance(e, str)] \
            if isinstance(p.get("events"), list) else []
        allowed = spec.allowed_events(permissions)
        events = [e for e in offered_events if e in self._event_handlers and e in allowed]
        for e in sorted(set(self._event_handlers) - set(events)):
            why = "the app doesn't offer it" if e not in offered_events else \
                f"it needs the {spec.EVENTS[e]} permission, which it wasn't given"
            print(f"aiconsole_plugin: not subscribed to {e}: {why}", file=sys.stderr)
        info = p.get("plugin") if isinstance(p.get("plugin"), dict) else {}
        if info.get("id") and info["id"] != self.id:
            print(f"aiconsole_plugin: the app calls this plugin {info['id']}; plugin.json says {self.id}",
                  file=sys.stderr)
        if isinstance(info.get("data"), str) and info["data"]:
            self._data_dir = Path(info["data"])
        settings = p.get("settings") if isinstance(p.get("settings"), dict) else {}
        self.settings = {**manifest_mod.settings_defaults(self.manifest), **settings}
        self.permissions, self.events, self.api = permissions, events, wanted
        self.app_version = str(p.get("app", ""))
        self.offered = p
        self._warn_unhandled()
        self._initialized.set()
        return Reply({"api": wanted, "events": events}, self._start_ready)

    def _warn_unhandled(self) -> None:
        """Say (in the log) which of its contributions that need the program have no handler."""
        missing = []
        for c in manifest_mod.contributions(self.manifest, "command"):
            if c.get("run") is True and c.get("id") not in self._commands:
                missing.append(f"command {c.get('id')}")
        for c in manifest_mod.contributions(self.manifest, "file-action"):
            if c.get("run") is True and c.get("id") not in self._file_actions:
                missing.append(f"file-action {c.get('id')}")
        missing += [f"panel {c.get('id')}" for c in manifest_mod.contributions(self.manifest, "panel")
                    if c.get("id") not in self._panels]
        missing += [f"sandbox-backend {c.get('id')}" for c in manifest_mod.contributions(self.manifest, "sandbox-backend")
                    if c.get("id") not in self._backends]
        for m in missing:
            print(f"aiconsole_plugin: {m} has no handler: using it answers with an error", file=sys.stderr)

    def _start_ready(self) -> None:
        def run_all() -> None:
            for fn in self._ready_handlers:
                try:
                    fn()
                except Exception:
                    traceback.print_exc(file=sys.stderr)
        if self._ready_handlers:
            threading.Thread(target=run_all, name="plugin-ready", daemon=True).start()

    def _shutdown(self, p: dict) -> None:
        self._stop()
        return None

    @staticmethod
    def _content(widget: Any, where: str) -> dict:
        if not isinstance(widget, dict) or "type" not in widget:
            raise RpcError(spec.INTERNAL_ERROR, f"{where} returned {type(widget).__name__}, not a widget")
        if why := ui.too_large(widget):
            raise RpcError(spec.TOO_LARGE, f"{where}: {why}")
        for x in ui.validate(widget):
            print(f"aiconsole_plugin: {where}: {x}", file=sys.stderr)
        return widget

    def _panel_open(self, p: dict) -> dict:
        panel, chat = _text(p, "panel"), _text(p, "chat", required=False)
        handler = self._panels.get(panel)
        if handler is None:
            raise RpcError(spec.NOT_FOUND, f"no panel {panel}")
        content = self._content(handler(PanelOpen(panel, chat)), f"panel {panel}")
        with self._lock:
            self._open.add((panel, chat))
        return {"content": content}

    def _panel_action(self, p: dict) -> dict:
        panel, chat, action = _text(p, "panel"), _text(p, "chat", required=False), _text(p, "action")
        handler = self._actions.get((panel, action)) or self._actions.get((panel, None))
        if handler is None:
            raise RpcError(spec.NOT_FOUND, f"panel {panel} has no action {action}")
        form = p.get("form") if isinstance(p.get("form"), dict) else {}
        result = handler(PanelAction(panel, chat, action, p.get("value"), form))
        return {} if result is None else {"content": self._content(result, f"panel {panel}'s action {action}")}

    def _command_run(self, p: dict) -> dict:
        command = _text(p, "command")
        handler = self._commands.get(command)
        if handler is None:
            raise RpcError(spec.NOT_FOUND, f"no command {command}")
        return self._outcome(handler(CommandRun(command, _text(p, "chat", False), _text(p, "args", False))),
                             f"command {command}")

    def _file_action_run(self, p: dict) -> dict:
        action = _text(p, "action")
        handler = self._file_actions.get(action)
        if handler is None:
            raise RpcError(spec.NOT_FOUND, f"no file action {action}")
        f = p.get("file") if isinstance(p.get("file"), dict) else None
        if f is None or not isinstance(f.get("path"), str):
            raise RpcError(spec.INVALID_PARAMS, "file is {\"name\", \"path\"}")
        ref = FileRef(str(f.get("name") or Path(f["path"]).name), f["path"])
        return self._outcome(handler(FileActionRun(action, _text(p, "chat", False), ref)), f"file action {action}")

    @staticmethod
    def _outcome(value: Any, where: str) -> dict:
        try:
            return outcome.check(value)
        except ValueError as e:
            raise RpcError(spec.INTERNAL_ERROR, f"{where}: {e}") from e

    def _backend(self, p: dict) -> tuple[str, Backend]:
        backend_id = _text(p, "backend")
        backend = self._backends.get(backend_id)
        if backend is None:
            raise RpcError(spec.NOT_FOUND, f"no sandbox backend {backend_id}")
        return backend_id, backend

    def _backend_state(self, p: dict) -> dict:
        _, backend = self._backend(p)
        state = backend.state()
        return (BackendState(state) if isinstance(state, str) else state).to_json()

    def _backend_run(self, p: dict) -> dict:
        backend_id, backend = self._backend(p)
        try:
            run_id = p.get("run")                 # the app's id for this run, sent back with its output
            request = RunRequest.from_params(p, send=lambda stream, text: self._send_output(stream, text, run_id))
        except TypeError as e:
            raise RpcError(spec.INVALID_PARAMS, str(e)) from e
        result = backend.run(request)
        if isinstance(result, dict):
            result = RunResult(**{k: v for k, v in result.items() if k in RunResult.__dataclass_fields__})
        if not isinstance(result, RunResult):
            raise RpcError(spec.INTERNAL_ERROR, f"backend {backend_id}'s run() returned {type(result).__name__}, "
                                                "not a RunResult")
        return result.to_json()

    def _send_output(self, stream: str, text: str, run_id: Any = None) -> None:
        if self._conn is not None:
            params = {"stream": stream, "text": text[: spec.MAX_OUTPUT]}
            if run_id is not None:
                params["run"] = run_id
            self._conn.notify("backend/output", params)

    # ---- the app's notifications ----------------------------------------------------------------

    def _note_now(self, method: str, params: Any) -> None:
        """The state a notification changes, in the order the messages came: a request read
        after `settings/changed` sees the new settings, one after `panel/close` the panel closed."""
        if not self._initialized.is_set():
            return
        p = params if isinstance(params, dict) else {}
        if method == "settings/changed":
            settings = p.get("settings") if isinstance(p.get("settings"), dict) else {}
            self.settings = {**manifest_mod.settings_defaults(self.manifest), **settings}
        elif method == "panel/close":
            with self._lock:
                self._open.discard((str(p.get("panel") or ""), str(p.get("chat") or "")))

    def _on_notification(self, method: str, params: Any) -> None:
        """The plugin's handlers for a notification (its state is already changed: _note_now)."""
        if not self._initialized.is_set():
            print(f"aiconsole_plugin: {method} before initialize, ignored", file=sys.stderr)
            return
        p = params if isinstance(params, dict) else {}
        if method == "event":
            name = p.get("name")
            handlers = self._event_handlers.get(name, []) if name in self.events else []
            data = p.get("data") if isinstance(p.get("data"), dict) else {}
            for fn in handlers:
                self._call(fn, Event(str(name), str(p.get("chat") or ""), data))
        elif method == "settings/changed":
            for fn in self._settings_handlers:
                self._call(fn, dict(self.settings))
        elif method == "panel/close":
            panel, chat = str(p.get("panel") or ""), str(p.get("chat") or "")
            if panel in self._panel_closed:
                self._call(self._panel_closed[panel], PanelOpen(panel, chat))
        else:
            print(f"aiconsole_plugin: unknown notification {method}, ignored", file=sys.stderr)

    @staticmethod
    def _call(fn: Callable[[Any], Any], arg: Any) -> None:
        try:
            fn(arg)
        except Exception:
            traceback.print_exc(file=sys.stderr)

    # ---- calling the app ------------------------------------------------------------------------

    def call(self, method: str, params: dict | None = None, *, timeout: float | None = spec.REQUEST_TIMEOUT) -> Any:
        """Send a request to the app and wait for its answer. Raises AppError for an error answer
        (`code`: spec.NOT_ALLOWED, NOT_FOUND …), CallTimeout, or Disconnected."""
        if self._conn is None or not self._initialized.is_set():
            raise RuntimeError("the app can be called once the handshake is done (see on_ready)")
        return self._conn.request(method, params, timeout)

    def notify(self, title: str, text: str) -> None:
        """A notification in the app (and macOS's, if the app isn't in front)."""
        self.call("ui/notify", {"title": title, "text": text})

    def update_panel(self, panel: str, content: dict, chat: str = "*") -> None:
        """New content for one of its panels, in one chat or ("*") every chat it is open in."""
        self._declared("panel", panel)
        self.call("panel/update", {"panel": panel, "chat": chat, "content": self._content(content, f"panel {panel}")})

    def chat_list(self) -> list[dict]:
        """The chats: [{"id", "title", "open"}]. Needs chat.read."""
        return list(self.call("chat/list").get("chats", []))

    def chat_messages(self, chat: str, last: int = 20) -> list[dict]:
        """A chat's last messages (at most 200): [{"role", "text"}]. Needs chat.read."""
        last = max(1, min(int(last), spec.MAX_MESSAGES))
        return list(self.call("chat/messages", {"chat": chat, "last": last}).get("messages", []))

    def draft(self, chat: str, text: str) -> None:
        """Put text in a chat's input box. Needs chat.write."""
        self.call("chat/draft", {"chat": chat, "text": text})

    def note(self, chat: str, text: str) -> None:
        """A note the model sees with your next message in a chat. Needs chat.write."""
        self.call("chat/note", {"chat": chat, "text": text})

    def send(self, chat: str, text: str) -> None:
        """Send a message to the model in a chat, once it isn't busy. Needs chat.send."""
        self.call("chat/send", {"chat": chat, "text": text})

    def workspace_list(self, chat: str, path: str = ".") -> list[dict]:
        """A folder in a chat's workspace: [{"name", "dir", "size"}]. Needs workspace."""
        return list(self.call("workspace/list", {"chat": chat, "path": path}).get("entries", []))

    def workspace_read(self, chat: str, path: str, offset: int = 0, limit: int | None = None) -> WorkspaceFile:
        """Read a file in a chat's workspace (`limit`: bytes, at most 8 MB). Needs workspace."""
        params: dict[str, Any] = {"chat": chat, "path": path, "offset": int(offset)}
        if limit is not None:
            params["limit"] = max(0, min(int(limit), spec.MAX_READ_BYTES))
        r = self.call("workspace/read", params)
        if isinstance(r.get("text"), str):
            data = r["text"].encode("utf-8")
            return WorkspaceFile(data, int(r.get("size", len(data))), r["text"])
        data = base64.b64decode(r.get("base64", ""))
        return WorkspaceFile(data, int(r.get("size", len(data))))

    def workspace_write(self, chat: str, path: str, content: str | bytes) -> int:
        """Write a file in a chat's workspace; returns its size. Needs workspace."""
        params: dict[str, Any] = {"chat": chat, "path": path}
        if isinstance(content, str):
            params["text"] = content
        else:
            params["base64"] = base64.b64encode(bytes(content)).decode("ascii")
        return int(self.call("workspace/write", params).get("size", 0))

    def app_check(self, app: str) -> dict:
        """Whether an outside app (an `app` permission's id) is up: {"up", "how"}."""
        return dict(self.call("app/check", {"app": app}))

    def app_start(self, app: str, *, timeout: float | None = 600.0) -> bool:
        """Start an outside app; you are asked first. True if it started."""
        return bool(self.call("app/start", {"app": app}, timeout=timeout).get("started"))

    def app_open(self, *, url: str | None = None, path: str | None = None, timeout: float | None = 600.0) -> bool:
        """Open an https address or a file on the Mac; you are asked first. True if it opened."""
        if (url is None) == (path is None):
            raise ValueError("app_open() takes a url or a path")
        if url is not None and not url.startswith("https://"):
            raise ValueError("app_open() opens https addresses")
        params = {"url": url} if url is not None else {"path": path}
        return bool(self.call("app/open", params, timeout=timeout).get("opened"))

    def log(self, text: str, level: str = "info") -> None:
        """A line in the app's log for the plugin (info, warn or error)."""
        if level not in ("info", "warn", "error"):
            raise ValueError("level is info, warn or error")
        if self._conn is None or not self._initialized.is_set():
            print(f"[{level}] {text}", file=sys.stderr)
            return
        self._conn.notify("log", {"level": level, "text": text})
