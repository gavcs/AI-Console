# aiconsole_plugin: AI Console plugins in Python

A plugin's program talks to AI Console over JSON-RPC on its stdin and stdout
([the protocol](../../docs/plugin-protocol.md)). This library does that part for you:
the handshake, the framing, the errors and the threads. You write handlers.

There is nothing to install. When a plugin's program is `python3`, the app runs it
with its own Python and puts this library on `PYTHONPATH`. It uses only the
standard library, on Python 3.12 or later.

## A plugin in two files

`plugin.json`:

```json
{
  "manifest": 1, "id": "you.hello", "name": "Hello", "version": "0.1.0",
  "description": "Says hello.", "author": "you", "license": "MIT",
  "source": "https://github.com/you/aiconsole-hello", "api": "0.2",
  "program": {"command": "python3", "args": ["${PLUGIN_DIR}/main.py"]},
  "permissions": [{"kind": "chat.read"}],
  "contributes": [
    {"kind": "command", "version": 1, "id": "count", "title": "Count the messages", "run": true},
    {"kind": "panel", "version": 1, "id": "status", "title": "Status"}
  ]
}
```

`main.py`:

```python
from aiconsole_plugin import Plugin, outcome, ui

plugin = Plugin()

@plugin.command("count")
def count(run):
    messages = plugin.chat_messages(run.chat, last=200)
    return outcome.show(f"{len(messages)} messages")

@plugin.panel("status")
def status(panel):
    return ui.column(ui.text("Status", style="title"), ui.button("Refresh", action="refresh"))

@plugin.action("status", "refresh")
def refresh(action):
    return status(action)

plugin.run()
```

Check it as the app would, then install its folder from **Settings → Plugins**:

```
python3 -m aiconsole_plugin check path/to/hello
```

[`sdk/examples/hello`](../examples/hello) is a fuller example: two commands, a panel
with a list, a form and a button, settings and an event.
[`sdk/examples/seatbelt-box`](../examples/seatbelt-box) is the reference sandbox backend.

## How it runs

- `Plugin()` reads `plugin.json` from `AICONSOLE_PLUGIN_DIR` (set by the app), or the
  folder you give it, or the main script's folder.
- `Plugin()` also takes over stdin and stdout for the protocol. From then on, anything
  written to stdout goes to stderr instead: `print()`, a C library, or a program you
  start. Stderr is the plugin's log (`plugin-data/<id>/log`, its last 1 MB). Something
  printed *before* `Plugin()` is made reaches stdout, where the app logs it and ignores
  it. So make the `Plugin` first.
- Each request from the app is handled on a thread of its own, so a slow handler
  doesn't hold up the others. Notifications (events, settings, panel closes) are
  handled one at a time, in the order they came. Guard any state that handlers share
  with a lock.
- A handler that raises is answered with an internal error (-32603) saying what it
  raised, and the traceback goes to the log. Raise `RpcError(code, message, data)` to
  answer with an error of your own.
- The app stops the program by sending `shutdown` and closing stdin, then kills it
  3 seconds later. `run()` returns when stdin closes.
- Write only in `plugin.data_dir`. The plugin's own folder is pinned: a changed file
  turns the plugin off. For the same reason, importing `aiconsole_plugin` stops Python
  writing `__pycache__` for modules imported after it, so import it before your own
  modules.

## Reference

### `Plugin`

| | |
|---|---|
| `Plugin(folder=None, *, max_workers=32)` | Reads the manifest and takes over stdio. |
| `plugin.run()` | Answers the app until it stops the program. |
| `plugin.id`, `plugin.dir`, `plugin.manifest` | The plugin, as its manifest says. |
| `plugin.data_dir` | Its storage folder, `plugin-data/<id>`. |
| `plugin.settings` | Its settings' values: the defaults, then the app's. Kept up to date. |
| `plugin.permissions`, `plugin.events` | What you allowed it, and the events the app will send. |
| `plugin.app_version`, `plugin.api`, `plugin.offered` | From the handshake (`offered`: its params). |
| `plugin.open_panels` | `{(panel, chat)}` of its panels that are open now. |

The decorators each check that `plugin.json` declares what they handle, and raise
`ValueError` if it doesn't.

| Decorator | Handler | Returns |
|---|---|---|
| `@plugin.command(id)` | `fn(CommandRun)`: `.command`, `.chat`, `.args` | an outcome, or `None` |
| `@plugin.file_action(id)` | `fn(FileActionRun)`: `.action`, `.chat`, `.file.name`, `.file.path` | an outcome, or `None` |
| `@plugin.panel(id)` | `fn(PanelOpen)`: `.panel`, `.chat` | the panel's content (a widget) |
| `@plugin.action(panel, action=None)` | `fn(PanelAction)`: `.panel`, `.chat`, `.action`, `.value`, `.form` | new content, or `None` to leave it. With no `action`, it takes the panel's actions that no other handler takes. |
| `@plugin.panel_closed(id)` | `fn(PanelOpen)` | — |
| `@plugin.on(event)` | `fn(Event)`: `.name`, `.chat`, `.data` | — |
| `@plugin.on_settings` | `fn(settings)`; `plugin.settings` is already new | — |
| `@plugin.on_ready` | `fn()`, after the handshake, on a thread of its own (it may loop) | — |
| `@plugin.on_shutdown` | `fn()` when the app stops the program; keep it short | — |
| `@plugin.backend(id)` | a `Backend` subclass or instance (see below) | — |

The handshake subscribes to the events you have handlers for, if the app offers them
and the plugin has their permission. The log says which ones it left out.

**Calling the app.** You can call the app once the handshake is done: in handlers, and
from `on_ready` on. Each call waits for the answer (30 s unless said otherwise). An
error answer raises `AppError` with `.code`, `.message` and `.data`, for example
`spec.NOT_ALLOWED` (-32001; `.data["permission"]` names the permission) or
`spec.NOT_FOUND` (-32003). A call with no answer in time raises `CallTimeout`. If the
app is gone, it raises `Disconnected`.

| Method | Needs |
|---|---|
| `notify(title, text)` | — |
| `update_panel(panel, content, chat="*")` | — |
| `chat_list()` → `[{"id", "title", "open"}]` | chat.read |
| `chat_messages(chat, last=20)` → `[{"role", "text"}]` | chat.read |
| `draft(chat, text)`, `note(chat, text)` | chat.write |
| `send(chat, text)` | chat.send |
| `workspace_list(chat, path=".")` → `[{"name", "dir", "size"}]` | workspace |
| `workspace_read(chat, path, offset=0, limit=None)` → `WorkspaceFile(.data, .size, .text)` | workspace |
| `workspace_write(chat, path, str_or_bytes)` → size | workspace |
| `app_check(app)` → `{"up", "how"}`, `app_start(app)` → bool | that `app` |
| `app_open(url=… or path=…)` → bool (you are asked first) | — |
| `log(text, level="info")` | — |
| `call(method, params=None, *, timeout=30)` | any request, as the protocol names it |

### Outcomes (`aiconsole_plugin.outcome`)

A command or file action returns `outcome.send(text)`, `outcome.draft(text)`,
`outcome.note(text)`, `outcome.show(text)`, or `None`.

| Outcome | What the app does | Needs |
|---|---|---|
| `send` | sends the text as your message | chat.send |
| `draft` | puts it in the input box | chat.write |
| `note` | adds a note the model sees with your next message | chat.write |
| `show` | shows it in the chat as the plugin's note | — |

### Widgets (`aiconsole_plugin.ui`)

Each function returns the widget's JSON.

| Function | Widget |
|---|---|
| `column(*children)`, `row(*children)` | Children, one by one or in lists. `None` is left out. |
| `text(text, style="body")` | Styles: `body`, `title`, `subtle`, `warning`, `error`, `mono`. |
| `link(text, url)` | https only. |
| `code(text, language=None, title=None)` | A code view. |
| `hex(data, offset=0)` | A hex view of bytes, at most 64 KB. |
| `list(items, action=None, selected=None)` | Items are `item(id, text, detail=None)`. |
| `table(columns, rows, action=None)` | Rows are `table_row(id, cells)` or `(id, cells)`. |
| `tree(items, action=None)` | Items are `item(id, text, children=[...])`. |
| `button(text, action, value=None)` | A button. |
| `form(id, fields, submit_text, submit_action)` | Fields are `field(id, label, type="text", default=, value=, choices=, min=, max=)`. |
| `separator()` | A line. |
| `validate(widget)` → problems; `too_large(widget)`; `count(widget)` | Checks the content. Over 2 MB or 5000 widgets is refused. |

Clicking an item, row, button or form sends `panel/action` with the widget's
`action`. Its `value` is the item's or row's id, or the button's value. For a form,
its `form` holds the fields' values.

### Sandbox backends

```python
from aiconsole_plugin import Backend, BackendState, RunRequest, RunResult

@plugin.backend("my-box")
class MyBox(Backend):
    def state(self):                      # "ready", or BackendState("stopped", "why")
        return "ready"
    def run(self, run: RunRequest) -> RunResult:
        run.output("stdout", "as it comes\n")     # optional: backend/output
        return RunResult(exit_code=0, stdout="the rest\n", seconds=0.1)
```

`RunRequest` has the fields of `backend/run`: `language`, `image`, `program`,
`script`, `argv`, `workspace`, `writable`, `stdin`, `network`, `memory_mb`,
`timeout`, `as_root`, `caps`, `box`, `keep`, `env` (and `environment()` as a dict),
`arch`, and `raw`. `RunResult` has `exit_code`, `stdout`, `stderr`, `stopped` (why a
limit stopped it), `error` (why it couldn't run), `seconds` and `note`. Output is cut
to 40 000 characters each. The chat's box (`box`) is a folder where the backend keeps
what installs and `keep` runs change. **Reset box** in the app deletes that folder, so
there is no message for it. A backend is offered only once it passes the probes:

```
python3 -m aiconsole_plugin check path/to/plugin --probes
```

### Testing (`aiconsole_plugin.harness`)

`PluginHarness` starts your program exactly as the app does. A `FakeApp` answers its
calls to the app. By default that is an app with no chats and no files, which
refuses calls the plugin has no permission for. Every call is recorded.

```python
from aiconsole_plugin.harness import PluginHarness

def test_count():
    with PluginHarness("path/to/hello") as h:
        h.app.respond("chat/messages", {"messages": [{"role": "user", "text": "hi"}]})
        assert h.run_command("count", chat="c1") == {"show": "1 messages"}
        assert h.app.calls_to("chat/messages") == [{"chat": "c1", "last": 200}]
        h.send_event("chat.turn_done", {"tool_calls": 0}, chat="c1")
        h.app.wait_for("panel/update")
```

`PluginHarness(folder, *, permissions=None, settings=None, events=None, data_dir=None, app=None, extra_env=…)`
gives you these:

- **Starting and stopping:** `start()`, `close()`, `log_text()`.
- **The app's requests:** `call(method, params)`, `open_panel`, `panel_action`,
  `close_panel`, `run_command`, `run_file_action`, `send_event`, `change_settings`,
  `backend_state`, `backend_run(backend, wait=None, **params)`.
- **Probes:** `probe(backend)`.

`FakeApp` has `respond(method, result | RpcError | fn(params))`, `calls`, `calls_to(method)`,
`notifications`, `wait_for(method)` and `wait_for_notification(method)`.

### The app's side (`aiconsole_plugin.client`, `aiconsole_plugin.probes`)

The app's code runner uses these to drive sandbox-backend plugins.

```python
from aiconsole_plugin.client import ProgramClient
from aiconsole_plugin.probes import probe_plugin

with ProgramClient(folder, data_dir=storage, on_notification=on_output) as client:
    client.initialize()                       # HandshakeError if it fails
    result = client.backend_run({"backend": "my-box", "language": "python", ...})

report = probe_plugin(folder, "my-box", data_dir=storage)   # report.ok, report.results
```

- **`ProgramClient(plugin_dir, *, data_dir, extra_env=None, sdk_path=None, python=None, on_request=None, on_notification=None)`**
  starts the program as section 2 of the protocol says. Its stderr goes to
  `<data_dir>/log`.
  - Methods: `initialize(permissions=, settings=, kinds=, events=, widgets=, apis=)`,
    `request(method, params, timeout)`, `notify`, `backend_state`, `backend_run`,
    `close()`, `kill()` and `alive`.
  - If the program dies, waiting requests fail at once with `Disconnected`.
- **`probe_plugin(...)`** starts a program of its own with a fresh
  `AICONSOLE_PROBE_SECRET` and runs the seven probes.
- **`run_probes(client, backend, workspace_root=...)`** runs them through a client you
  already have.
