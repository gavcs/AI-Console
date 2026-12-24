# The plugin protocol (plugin API 0.2)

This is the exact contract between AI Console and a plugin: the kinds of
contribution a manifest may declare, and the messages between the app and the
plugin's program. [plugins.md](plugins.md) explains the ideas behind it; this
document is what both sides are built and tested against. The Python library
in `sdk/python` (`aiconsole_plugin`) implements the plugin's side.

**API versions.** `0.1` (phase 1) has the data-only kinds (`tool-server`,
`system`, `switch`). `0.2` adds a program and the kinds below. An app with
API 0.2 also takes plugins written for 0.1. A manifest says `"api": "0.2"` to
use anything new here.

## 1. Kinds of contribution (version 1 of each)

Every contribution has `kind`, `version` (1) and `id` (lowercase letters,
digits and `-`, at most 32, unique within its plugin and kind). Unknown keys
are ignored. Text shown to the user is plain text (never HTML), cut to the
lengths given.

### `command`

A slash command in the chat's input, and an entry in the chat's **Plugins**
menu.

```json
{"kind": "command", "version": 1, "id": "triage",
 "title": "Triage a binary", "description": "File type, strings, imports, behaviour",
 "slash": "triage",
 "prompt": "Triage {args}: what kind of file it is, its strings, imports and suspicious behaviour."}
```

| Key | Meaning |
|---|---|
| `title` | Its name in the menu (60). Required. |
| `description` | One line (200). |
| `slash` | Typing `/<slash> …` runs it. Lowercase, digits, `-`. Default: its `id`. |
| `prompt` | A message template: `{args}` is what follows the command, `{chat}` the chat's id. The app sends it as your message (you see it in the chat). |
| `run` | `true`: the app asks the plugin's program instead (`command/run`, section 4). |

A command has `prompt` or `run`, not both. A `run` command needs a `program`.

### `file-action`

Offered on a file attached to a chat (its chip, before you send it) and on
files in the chat's workspace that match.

```json
{"kind": "file-action", "version": 1, "id": "triage-file",
 "title": "Triage this binary",
 "match": {"extensions": ["exe", "dll", "so", "elf", "bin"], "magic": ["7f454c46", "4d5a", "cffaedfe", "cefaedfe"]},
 "prompt": "Triage the attached binary {file}."}
```

`match.extensions` (lowercase, no dot) and `match.magic` (hex prefixes of the
file's first bytes, at most 16 bytes each): a file matches if either does.
`prompt` (with `{file}`: the file's name, and `{path}`: its path in the
workspace, or for an attachment its name, so where it is on your Mac stays out
of the prompt) or `run` (`file-action/run`, which gets its path), as for a
command.

### `chat-preset`

Offered on the start page (**Start from**) and in a new chat's empty state.

```json
{"kind": "chat-preset", "version": 1, "id": "analyze",
 "title": "Analyze a binary", "description": "Ghidra tools, the Kali system, the findings notebook",
 "instructions": "You are helping reverse engineer a binary. Record each finding with the findings tool.",
 "servers": ["ghidra", "findings"], "run_code": true, "system": "kali",
 "message": "I've attached a binary: start with a triage."}
```

| Key | Meaning |
|---|---|
| `title`, `description` | As for a command. |
| `instructions` | Given to the model with the chat's first message, as the app's note (4000). |
| `servers` | MCP servers (by name) the chat starts with, of those you have set up; others are left out, said so. |
| `run_code` | Turns **Run code** on. |
| `system` | The chat's sandbox system, if it exists and its switches are on. |
| `message` | Put in the input box, for you to edit and send. |

### `panel`

A view in the chat's side panel, on its **Plugins** tab, filled and updated by
the plugin's program. Needs a `program`.

```json
{"kind": "panel", "version": 1, "id": "functions", "title": "Functions"}
```

Its content is a tree of widgets (section 5), sent by the program as the
answer to `panel/open` and in `panel/update`.

### `card`

How the result of a tool call is shown in the chat, by the tool's name.

```json
{"kind": "card", "version": 1, "id": "decompiled",
 "tool": "ghidra__decompile_function", "show": "code", "language": "c"}
```

`tool` is the tool's full name as the model calls it (`<server>__<tool>`), or
a pattern with `*` (`ghidra__decompile*`). `show`: `code` (a code card with
Copy, in `language`), `markdown` (rendered), or `text` (as it is, monospaced).
A card changes only how the result looks; the model gets it unchanged.

### `settings`

The plugin's settings, a form in **Settings → Plugins** under the plugin.

```json
{"kind": "settings", "version": 1, "id": "main",
 "fields": [
   {"id": "url", "label": "Ghidra's address", "type": "text", "default": "http://127.0.0.1:8089"},
   {"id": "limit", "label": "Functions listed", "type": "number", "default": 500, "min": 10, "max": 10000},
   {"id": "verbose", "label": "Log every call", "type": "checkbox", "default": false},
   {"id": "mode", "label": "Mode", "type": "choice", "choices": ["fast", "thorough"], "default": "fast"},
   {"id": "token", "label": "API token", "type": "secret"}]}
```

One `settings` contribution per plugin. Values are kept in
`plugin-data/<id>/settings.json` (readable by you only), given to the program
in `initialize` and in `settings/changed`. A `secret` is shown as dots.

### `sandbox-backend`

Phase 3: see section 7.

## 2. The program

```json
"program": {"command": "python3", "args": ["${PLUGIN_DIR}/main.py"]}
```

- `command` is a path relative to the plugin's folder, an absolute path, or
  `python3`, which is the app's own Python, with `aiconsole_plugin` importable.
  `${PLUGIN_DIR}`, `${PLUGIN_DATA}` and `${HOME}` work in `command` and `args`.
- It runs as you, in the plugin's folder, with only these variables: `PATH`
  (the system's and Homebrew's folders), `HOME`, `LANG`, `TMPDIR` (a folder in
  its storage), `AICONSOLE_PLUGIN_ID`, `AICONSOLE_PLUGIN_DIR`,
  `AICONSOLE_PLUGIN_DATA`, `AICONSOLE_API` and, for `python3`, `PYTHONPATH`
  (the library), `PYTHONUNBUFFERED=1` and `PYTHONDONTWRITEBYTECODE=1`. None of
  the app's keys or settings.
- **It must not write in its own folder:** an installed plugin's files are
  pinned, and a file it adds there (a cache, a log) turns the plugin off. What
  it keeps goes in its storage, `AICONSOLE_PLUGIN_DATA`.
- **When it runs:** the app starts it when the app starts and when the plugin
  is turned on, and stops it when the app quits or the plugin is turned off,
  removed or found changed. Before starting it, the app checks the plugin's
  files in full (pinning).
- **Stopping:** the app sends `shutdown`, closes stdin, and kills the program
  if it is still there 3 seconds later.
- **Crashes:** it is started again after 1, 2, 4 and 8 seconds; at the 5th
  crash within 10 minutes it is left stopped, with its problem shown in
  **Settings → Plugins** and its log (`plugin-data/<id>/log`, its stderr, the
  last 1 MB kept).

## 3. Messages

JSON-RPC 2.0, one JSON object per line (UTF-8, `\n`), on the program's stdin
(from the app) and stdout (to the app). A line is at most 8 MB; a longer one
is a protocol error and the program is stopped. Anything a program writes to
stdout that is not a JSON-RPC message is logged and ignored.

- Requests have an `id` (number or string) and get exactly one response.
  Notifications have none.
- Either side may send requests at any time after the handshake; responses may
  come in any order.
- **Timeouts:** the app waits 30 s for a response (`backend/*`: as long as the
  run's own time limit, plus 30 s). A request the program doesn't answer in
  time is answered for it with an error, and the program keeps running.
- **Errors** (`error.code`): `-32700` not JSON, `-32600` not a request,
  `-32601` unknown method, `-32602` bad parameters, `-32603` internal error,
  and the app's own: `-32001` not allowed (a permission it wasn't given:
  `error.data.permission` names it), `-32002` you said no, `-32003` not found
  (a chat, a panel, a file), `-32004` too large.
- **Unknown methods** must be answered with `-32601`, and both sides must cope
  with getting one. A request before `initialize`, or a second one, is answered
  `-32600`; an unknown panel, command, file action or backend id `-32003`;
  parameters of the wrong type `-32602`.

## 4. The handshake and the methods

### `initialize` (app → plugin, first)

```json
{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
  "app": "0.1.0", "api": ["0.1", "0.2"],
  "kinds": {"command": [1], "file-action": [1], "chat-preset": [1], "panel": [1], "card": [1],
            "settings": [1], "sandbox-backend": [1]},
  "widgets": {"column": 1, "row": 1, "text": 1, "code": 1, "hex": 1, "list": 1, "table": 1, "tree": 1,
              "button": 1, "form": 1, "separator": 1, "link": 1},
  "events": ["chat.opened", "chat.message", "chat.turn_done", "chat.tool_call", "run.finished",
             "file.attached", "workspace.changed", "app.quitting"],
  "permissions": [{"kind": "chat.read"}, {"kind": "files"}],
  "plugin": {"id": "gavcs.reverse-engineering", "dir": "/…", "data": "/…/plugin-data/gavcs.reverse-engineering"},
  "settings": {"url": "http://127.0.0.1:8089"}}}
```

`permissions` are those you allowed it. The answer says what the program
uses, from what was offered; the app sends it only those events.

```json
{"jsonrpc": "2.0", "id": 1, "result": {"api": "0.2", "events": ["chat.turn_done", "file.attached"]}}
```

An `api` the app doesn't support, or an event the plugin isn't allowed
(section 6), is a failed handshake: the program is stopped and the problem
shown.

### App → plugin

| Method | Params | Result |
|---|---|---|
| `shutdown` | — | `null`; then stdin closes |
| `panel/open` | `panel`, `chat` | `{"content": <widget>}` |
| `panel/close` *(notification)* | `panel`, `chat` | — |
| `panel/action` | `panel`, `chat`, `action`, `value` (the item or button's value), `form` (the form's field values, if any) | `{"content": <widget>}` to replace the panel, or `{}` |
| `command/run` | `command`, `chat`, `args` (text after the command) | an **outcome** |
| `file-action/run` | `action`, `chat`, `file` (`{"name", "path"}`: the path in the workspace, or the attached file's path) | an **outcome** |
| `settings/changed` *(notification)* | `settings` (all values) | — |
| `event` *(notification)* | `name`, `chat`, `data` (section 6) | — |

An **outcome** is `{}` or one of `{"send": text}` (sent as your message),
`{"draft": text}` (put in the input box), `{"note": text}` (a note the model
sees with your next message) and `{"show": text}` (shown in the chat as the
plugin's note, not sent). `send` needs `chat.send`; `draft` and `note` need
`chat.write`; `show` needs nothing.

### Plugin → app

| Method | Params | Result | Needs |
|---|---|---|---|
| `ui/notify` | `title` (60), `text` (300) | `{}` | — |
| `panel/update` | `panel`, `chat` (or `"*"`: every chat it is open in), `content` | `{}` | — |
| `chat/list` | — | `{"chats": [{"id", "title", "open"}]}` | `chat.read` |
| `chat/messages` | `chat`, `last` (default 20, at most 200) | `{"messages": [{"role", "text"}]}` | `chat.read` |
| `chat/draft` | `chat`, `text` | `{}` | `chat.write` |
| `chat/note` | `chat`, `text` | `{}` | `chat.write` |
| `chat/send` | `chat`, `text` | `{}` (sent once the chat isn't busy; starts `[From the <plugin> plugin]`, so the model and the saved chat show whose it is) | `chat.send` |
| `workspace/list` | `chat`, `path` (default `.`) | `{"entries": [{"name", "dir", "size"}]}` | `workspace` |
| `workspace/read` | `chat`, `path`, `offset`, `limit` (bytes, at most 6 MB, so its base64 fits in a line) | `{"text"}` or `{"base64"}`, `size` | `workspace` |
| `workspace/write` | `chat`, `path`, `text` or `base64` (at most 6 MB) | `{"size"}` | `workspace` |
| `app/check` | `app` (an `app` permission's id) | `{"up": bool, "how"}` | that `app` |
| `app/start` | `app` | `{"started": bool}`: you are asked first | that `app` |
| `app/open` | `url` (https) or `path` | `{"opened": bool}`: you are asked first | — |
| `log` *(notification)* | `level` (`info`, `warn`, `error`), `text` | — | — |

Workspace paths are relative to the chat's workspace; one that leaves it (by
`..`), goes through a link (any part of it), or names anything but a plain file
or folder is refused (`-32003`). Writes go to a new file renamed into place, so
they never write through anything. `ui/notify` is at most one every 2 seconds
(`-32004`), and a plugin has one question to you open at a time (`app/start`,
`app/open`: `-32002` while one is). A request before the handshake is answered
`-32600`. `chat` is a chat's id, as events and
`chat/list` give it.

## 5. Widgets (panel v1)

A widget is an object with `type`. Unknown types are drawn as a line saying
so; unknown keys are ignored. Text is plain. A panel's content is at most
2 MB and 5000 widgets.

| Type | Keys |
|---|---|
| `column`, `row` | `children` |
| `text` | `text`, `style`: `body` (default), `title`, `subtle`, `warning`, `error`, `mono` |
| `link` | `text`, `url` (https; opened after you say yes) |
| `code` | `text`, `language`, `title` |
| `hex` | `base64`, `offset` (of the first byte, for the left column), at most 64 KB |
| `list` | `items`: `[{"id", "text", "detail"}]`, `action` (sent with the clicked item's `id` as `value`), `selected` |
| `table` | `columns`: `["…"]`, `rows`: `[{"id", "cells": ["…"]}]`, `action` |
| `tree` | `items`: `[{"id", "text", "children": [...]}]`, `action` |
| `button` | `text`, `action`, `value` |
| `form` | `id`, `fields` (as a `settings` field, plus `value`), `submit`: `{"text", "action"}` |
| `separator` | — |

`action` is a name the program chooses; clicking sends `panel/action`.

## 6. Events

Sent as `event` notifications to programs that asked for them and are allowed:

| `name` | When | `data` | Needs |
|---|---|---|---|
| `chat.opened` | A chat is shown (new or continued) | `{"title"}` | `chat.read` |
| `chat.message` | Your message is sent, or the model's reply is complete | `{"role", "text"}` | `chat.read` |
| `chat.turn_done` | The model finished a reply | `{"tool_calls"}` (how many) | `chat.read` |
| `chat.tool_call` | A tool call's result came back | `{"tool", "arguments", "result"}` (result cut to 64 KB) | `chat.read` |
| `run.finished` | A sandbox run ended | `{"language", "purpose", "exit_code", "report"}` | `chat.read` |
| `file.attached` | You attached a file | `{"name", "path", "size"}` | `files` |
| `workspace.changed` | Files in the workspace changed (at most every 2 s) | `{"paths"}` | `workspace` |
| `app.quitting` | The app is quitting | `{}` | — |

## 7. Sandbox backends (plugin API 0.2, phase 3)

```json
{"kind": "sandbox-backend", "version": 1, "id": "seatbelt-box",
 "title": "Seatbelt box", "name": "a Seatbelt box", "isolation": "process",
 "linux": false, "intel": false, "languages": ["python", "bash", "sh"],
 "root_warning": ""}
```

| Key | Meaning |
|---|---|
| `title` | On cards and in Settings → Sandbox (40). |
| `name` | In "… needs a Seatbelt box" (40). Default: `title`. |
| `isolation` | `vm`, `container` or `process`: what keeps the code from your Mac, shown on every card. |
| `linux` | It runs Linux images: systems, the box, installs, root and powers can be asked of it. |
| `intel` | It can run Intel (x86_64) programs. |
| `languages` | What it runs when `linux` is false (it gets the code and the language). |
| `root_warning` | Shown on a card that runs as root in it, and such runs always ask. |

Its id must not be one of the app's (`apple`, `docker`, `seatbelt`, `auto`)
or another plugin's. It is offered in **Settings → Sandbox → Code runner
sandbox** only after it passed the **probes** (below) for its current files;
it is never part of Automatic.

The code runner starts the program itself (one per chat's code runner, the
same environment as section 2) and sends, after `initialize`:

| Method | Params | Result |
|---|---|---|
| `backend/state` | `backend` | `{"state": "ready"}` or `{"state": "…", "why": "…"}` |
| `backend/run` | `run` (the app's id for this run), `backend`, `language`, `image` (for `linux`), `program`, `script` (its path, in the workspace), `argv` (instead of `program script`, if set), `workspace`, `writable` (folders it may write besides the workspace), `stdin`, `network`, `memory_mb`, `timeout` (s), `as_root`, `caps`, `box` (the chat's box folder: keep what it changes there if `keep`), `keep`, `env` (`["NAME=value"]`), `arch` | `{"exit_code", "stdout", "stderr", "stopped" (why, if a limit stopped it), "error" (why it couldn't run), "seconds", "note"}` |
The chat's box (`box`) is a folder the backend keeps what installs and `keep`
runs change in (as the app's own sandboxes do); **Reset box** deletes it, so a
backend needs no message for that. A background job (`start_job`) is a
`backend/run` with the job's time limit, run by a helper of the code runner
that writes its output to the job's file as it comes.

While a run is going the program may send `backend/output` notifications
(`{"run", "stream": "stdout"|"stderr", "text"}`, `run` as the request gave it) so that a background job's output
shows as it comes; the result's `stdout` and `stderr` are then what wasn't
sent that way. Output is cut to 40 000 characters each.

**The probes**, run through the backend before it is offered (and again from
**Check** in Settings → Sandbox): each must hold or the backend isn't offered.

| Probe | Holds when |
|---|---|
| runs | `print(6*7)` prints `42` |
| workspace | a file it writes in the workspace is there on the Mac afterwards |
| no network | it can't reach a listener the probe opens on this Mac, nor the internet, without `network` |
| your files | it can't read a file the probe puts in your home folder |
| no writes outside | a file it tries to write next to that one is not there afterwards |
| time limit | a run that sleeps longer than its `timeout` is stopped (`stopped` says so) within 10 s of it |
| clean environment | it doesn't see a variable the code runner has (`AICONSOLE_PROBE_SECRET`) |

The probes and their results are kept in `plugins.json` with a digest of the
plugin's files: a change to its files means it must pass them again. The app
passes that digest to the code runner (`--backend-digest`), which checks the
files again before it starts the plugin's program.
