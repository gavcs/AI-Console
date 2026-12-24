# Plugins: the foundations

**Status: phases 0 to 4 built** (section 14), but for signing and API 1.0: manifests, installing,
pinning, Settings → Plugins, plugins' programs and the protocol, every kind of
contribution below but `provider`, and sandboxes from plugins with their
probes. [plugin-protocol.md](plugin-protocol.md) is the exact contract (plugin
API 0.2). The plugin system is a **preview
(API 0.x)** while only first-party plugins use it: anything here may change.
It is frozen as **1.0** when outside authors are invited, and after that it
only grows: nothing a published plugin relies on is taken away.

This document fixes the parts every plugin depends on, the ones that would
break every published plugin if they changed later:

- what a plugin is, on disk;
- its manifest;
- how it runs and talks to the app;
- what it may do (permissions) and why you can trust it (installing, pinning,
  updating);
- how it reaches other applications;
- how all of this stays compatible as it grows.

What each kind of contribution looks like in detail (a panel's widgets, a
sandbox backend's commands …) is left to be designed when the first real
plugin needs it. The foundations are built so that any number of new kinds
can be added later without touching the ones already there.

## Contents

1. [What a plugin can be](#1-what-a-plugin-can-be)
2. [On disk](#2-on-disk)
3. [Names](#3-names)
4. [The manifest](#4-the-manifest)
5. [Kinds of contribution](#5-kinds-of-contribution)
6. [The plugin's program and the protocol](#6-the-plugins-program-and-the-protocol)
7. [Events](#7-events)
8. [Other applications](#8-other-applications)
9. [Permissions](#9-permissions)
10. [Installing, trusting, updating](#10-installing-trusting-updating)
11. [Versions and compatibility](#11-versions-and-compatibility)
12. [What stays in the app](#12-what-stays-in-the-app)
13. [Decided later](#13-decided-later)
14. [Phases](#14-phases)

## 1. What a plugin can be

A plugin is a bundle of **contributions**, any mix of them, with or without a
program of its own. The range is meant to be wide. Some examples, all of which
these foundations must allow:

| Plugin | What it contributes |
|---|---|
| Reverse engineering (first-party) | Ghidra and HexStrike tool servers, an "Analyze a binary" chat preset, an RE toolkit system, panels (functions, decompiled code, cross-references, hex), a findings notebook for each binary, renames written back to Ghidra |
| VS Code bridge | The file and selection open in VS Code sent to the chat, the model's edits shown as diffs in VS Code, "Ask about this" from VS Code's menu |
| A Linux distro pack | Systems only: no program, nothing runs |
| Windows VM | A sandbox backend, its setup page and its opt-in switch |
| Burp Suite or Wireshark | Tool servers that read the proxy history or a capture, and a panel of findings |
| A team's ticket system | A tool server and a command (`/ticket`) |
| A report writer | A command that turns a chat's findings into a Markdown report in the workspace |

The app does not load plugin code into itself, ever (section 6), so a plugin
can be written in any language, can't crash the app, and never runs inside it.

## 2. On disk

Everything lives in the app's data folder:

```
<data>/plugins/<plugin id>/          the plugin as installed: plugin.json and its files
<data>/plugin-data/<plugin id>/      its own storage, kept apart so an update or a
                                     reinstall doesn't touch it, and so pinning (section 10)
                                     covers only the plugin's own files
<data>/plugin-data/<plugin id>/log   its program's stderr
<data>/plugins.json                  the app's record: for each plugin, its version, source,
                                     file hashes, whether it is on, and the permissions you gave
```

A plugin never writes in `plugins/`, only in its own `plugin-data/` folder.

## 3. Names

- **Plugin id:** `owner.name`, lowercase, e.g. `gavcs.reverse-engineering`.
  `owner` is the author's GitHub user or organization, which keeps two authors'
  ids from colliding. Pattern: `^[a-z0-9][a-z0-9-]{0,38}\.[a-z0-9][a-z0-9-]{0,62}$`.
- **Contribution id:** unique within its plugin and its kind, e.g. `functions`
  for a panel. Its full id is `<plugin id>:<contribution id>`.
- **Names the model sees** (a tool server's name, a system's id) are the
  contribution's own id, so they stay short. If one clashes with the app's own
  or another plugin's, the install is refused, naming the clash. Nothing is
  silently renamed.

## 4. The manifest

`plugin.json` at the top of the plugin's folder:

```json
{
  "manifest": 1,
  "id": "gavcs.reverse-engineering",
  "name": "Reverse engineering",
  "version": "0.3.0",
  "description": "Ghidra and HexStrike in your chats, with panels for functions and decompiled code.",
  "author": "gavcs",
  "license": "MIT",
  "source": "https://github.com/gavcs/aiconsole-reverse-engineering",
  "api": "0.1",
  "app": ">=0.3.0",

  "program": {"command": "python3", "args": ["${PLUGIN_DIR}/main.py"]},

  "permissions": [
    {"kind": "chat.read"},
    {"kind": "workspace"},
    {"kind": "app", "id": "ghidra", "how": "http://127.0.0.1:8089", "start": "ghidraRun"}
  ],

  "contributes": [
    {"kind": "tool-server", "version": 1, "id": "ghidra", "server": {"...": "as in presets/*.json"}},
    {"kind": "system", "version": 1, "id": "re-toolkit", "system": {"...": "as in sandbox_systems.json"}},
    {"kind": "panel", "version": 1, "id": "functions", "title": "Functions"}
  ],

  "downloads": [{"what": "the RE toolkit system's image", "size_mb": 400}],
  "warnings": ["Renames are written back to your Ghidra project."]
}
```

Fields:

| Field | Required | Meaning |
|---|---|---|
| `manifest` | yes | This file's format version. Only `1` exists. |
| `id`, `name`, `version`, `description` | yes | `version` is semantic versioning (`1.4.2`). |
| `author`, `license`, `source` | yes | `license` is an SPDX id. `source` is where its code can be read (https). |
| `api` | yes | The plugin API it is written for (section 11). |
| `app` | no | The app versions it works with, e.g. `>=0.3.0`. |
| `program` | no | The program the app starts for it (section 6). A plugin of data only has none. |
| `permissions` | no | What it asks for (section 9). Nothing asked, nothing given. |
| `contributes` | yes | Its contributions (section 5). |
| `downloads`, `warnings` | no | Shown before you install or turn something on. |

Text values may use `${PLUGIN_DIR}` (the plugin's folder), `${PLUGIN_DATA}`
(its storage), `${APP_PYTHON}` and `${HOME}`, as presets already do.

**Rules that keep the manifest open-ended:**

- A key the app doesn't know, at the top or inside a contribution, is
  **ignored**, so a newer plugin still installs on an older app.
- A contribution whose `kind` the app doesn't know, or whose `version` is
  newer than the app supports, is **skipped**, with a note on the install page
  ("needs a newer QwO: panel v2"). The rest of the plugin still works.
- A plugin can say a contribution is essential (`"required": true`): if that
  one is skipped, the plugin is refused instead.

## 5. Kinds of contribution

The list of kinds is open-ended. Each kind has its own version, so one kind
can change (`panel` 2) while the others stay put. A kind is "designed" when
its version 1 is written down; until then its name is only reserved.

| Kind | What it adds | Where it shows | Status |
|---|---|---|---|
| `tool-server` | An MCP server whose tools the model can call | Start page (as MCP servers now) | Nearly free: the `presets/*.json` server format |
| `system` | A Linux system for the sandbox | Chat's System picker, `list_systems` | Nearly free: the `sandbox_systems.json` format |
| `switch` | An opt-in switch, with its size and warning | Settings → Sandbox (as Intel, other CPUs, Windows) | Nearly free: the switches that exist now |
| `chat-preset` | Instructions, tools on, a default system, a first message | Start page | Designed with the RE plugin |
| `command` | A slash command or button: sends a prompt, or asks the plugin | Chat input, chat toolbar | Designed with the RE plugin |
| `file-action` | Offered for matching files (by type, extension or magic bytes) | Attachments, workspace | Designed with the RE plugin |
| `panel` | A view the plugin fills and updates, from the app's own widgets | Beside the chat, or a tab | Designed with the RE plugin |
| `card` | How a tool result or run is shown in the chat (e.g. decompiled code as a code view) | Chat | Designed with the RE plugin |
| `settings` | The plugin's own settings page | Settings → Plugins | Designed with the RE plugin |
| `sandbox-backend` | A new place for runs (a VM, a remote machine) | Settings → Sandbox, run cards | Designed with the Windows VM |
| `provider` | A model provider | Settings → Providers | Reserved, not before 1.0 |

Panels and cards are **data, not code**: the plugin describes them with the
app's widgets (lists, tables, trees, text, a code view, a hex view, forms,
buttons), and the app draws them in its theme. New widgets are added to the
app as plugins need them, each one versioned like a kind.

## 6. The plugin's program and the protocol

**Out of process, always.** If a plugin has a `program`, the app starts it as
a separate process. It runs as you, in the plugin's folder, with a short list
of environment variables (no API keys, none of the app's own secrets) plus
`AICONSOLE_PLUGIN_DIR`, `AICONSOLE_PLUGIN_DATA` and `AICONSOLE_API`.

**Transport:** JSON-RPC 2.0, one message per line, on the program's stdin and
stdout, the same framing as MCP's stdio transport, so existing libraries work.
Its stderr goes to its log.

**When it runs:** started when something needs it (a panel opens, an event it
subscribed to happens, an outside app it watches appears), and stopped when
the app quits or the plugin is turned off. If it crashes, it is started again
with a growing delay, and after a few crashes it is turned off, saying so.

**Start-up handshake** (`initialize`), before anything else:

```json
→ {"method": "initialize", "params": {
     "app": "0.3.0", "api": ["0.1"],
     "kinds": {"panel": [1], "command": [1], "sandbox-backend": [1]},
     "events": ["chat.message", "chat.turn_done", "run.finished", "file.attached"],
     "permissions": [{"kind": "chat.read"}, {"kind": "workspace"}],
     "data": "<data>/plugin-data/gavcs.reverse-engineering"}}
← {"result": {"api": "0.1",
     "kinds": {"panel": 1, "command": 1},
     "events": ["chat.turn_done", "file.attached"]}}
```

Each side says what it supports. The plugin picks the API version, the kind
versions and the events it wants from what the app offers. The app then sends
only those. This is how a newer app talks to an older plugin and the other
way round.

**Messages after that** are named `<area>/<action>`: `panel/open`,
`panel/update`, `command/run`, `backend/run`, `event` … Each area belongs to
a kind (or to the core: `ui/`, `chat/`, `app/`), and is specified with it.
A message the other side doesn't know gets JSON-RPC's "method not found",
and both sides must cope with that.

**A plugin's tool servers are separate.** A `tool-server` contribution is an
MCP server that the model talks to, started per chat as MCP servers are now.
The plugin's program is for the app: panels, commands, events, outside apps.
The two can share code and talk to each other however the plugin likes.

**Things a plugin may ask the app for** (each needs its permission, section 9):

| Request | Does |
|---|---|
| `ui/notify` | A notification in the app (and macOS's, if the app isn't in front) |
| `panel/update` | New content for one of its panels |
| `chat/draft` | Puts text in a chat's input box, for you to edit and send |
| `chat/note` | Adds a note the model sees with your next message (marked as from the plugin) |
| `chat/send` | Sends a message to the model in a chat, marked as from the plugin |
| `workspace/read`, `workspace/write` | Reads or writes the chat's workspace |
| `app/open` | Opens a file or web address on the Mac (asks you first) |

## 7. Events

Events are how a plugin reacts to what happens in the app without the app
knowing about the plugin. The plugin subscribes in the handshake; each event
needs the permission that covers its contents.

| Event | When | Needs |
|---|---|---|
| `chat.message` | A message is added to a chat (yours or the model's) | `chat.read` |
| `chat.turn_done` | The model finishes a reply | `chat.read` |
| `chat.tool_call` | The model calls a tool, and its result | `chat.read` |
| `run.finished` | A sandbox run or job ends, with its report | `chat.read` |
| `file.attached` | A file is attached to a chat | `files` |
| `workspace.changed` | A file in the chat's workspace changes | `workspace` |
| `app.started`, `app.quitting` | — | — |

The list grows the same way kinds do: a new event is added with a name, and
a plugin that doesn't ask for it never sees it.

## 8. Other applications

Many plugins exist to connect the app with another program: Ghidra, IDA,
Binary Ninja, VS Code, Burp Suite, Wireshark, a browser. The foundations give
them three things.

**A declared link.** Each outside app a plugin talks to is an `app`
permission:

```json
{"kind": "app", "id": "vscode", "name": "VS Code",
 "how": "unix:${PLUGIN_DATA}/vscode.sock",
 "start": "code", "companion": "https://marketplace.visualstudio.com/items?itemName=…"}
```

| Field | Meaning |
|---|---|
| `how` | How it connects: `http://127.0.0.1:<port>`, `unix:<socket>`, `stdio` (a program the plugin starts), or `ssh:<host>` (on another machine) |
| `start` | How to start the app if it isn't running (only when you ask for it) |
| `companion` | The extension or script the app needs on its side (a Ghidra extension, a VS Code extension), shown with how to install it |

The install page lists these: "Talks to Ghidra on this Mac (port 8089).
Needs the GhidraMCP extension in Ghidra." Only `127.0.0.1` and Unix sockets
count as "on this Mac"; any other address is shown as the network.

**The app's help with services**, generalized from what Ghidra's preset
already does: checking that the app is up, starting it when you ask, waiting
for it, an SSH tunnel for one on another machine, and a status line with
what to do when it isn't reachable. A plugin can use this or do it itself.

**Events both ways.** The plugin's program sits between the two: it turns
the outside app's events into app requests (VS Code's selection → `chat/draft`
or a panel; a function renamed in Ghidra → `panel/update`), and the app's
events into calls to the outside app (`chat.tool_call` with a rename → Ghidra).
The model reaches the outside app through the plugin's tool servers, so every
change it makes there is a tool call you see (and, where the plugin marks it,
approve) in the chat.

## 9. Permissions

A plugin gets only what it asks for in its manifest and you accept at install.
Asking for something new in an update asks you again.

| Permission | Gives | Enforced by |
|---|---|---|
| `storage` | Its own `plugin-data` folder | Always given |
| `chat.read` | Chats' messages, tool calls and run reports, as events and on request | The app (it sends nothing without it) |
| `chat.write` | `chat/draft` and `chat/note` | The app |
| `chat.send` | `chat/send`: messages to the model, which uses your plan or API credit | The app, and each one is marked in the chat |
| `workspace` | The chat's workspace (read and write) | The app, for what it sends; see below |
| `files` | Files attached to chats | The app |
| `app` | A link to one outside app (section 8) | Declared |
| `network` | Anything beyond this Mac and its declared apps | Declared |
| `sandbox` | Running code in the chat's sandbox, through the usual approval cards | The app |

**What the app can and can't enforce.** The app controls what it gives a
plugin through the protocol, and enforces that. But a plugin's program runs
as you: it could open your files or the network itself, whatever its
manifest says. So:

- the install page says so in plain words: installing a plugin with a program
  means trusting its author;
- `app` and `network` are what the plugin **declares**, shown so you can judge
  it, and checked where the app can (for example, a plugin that declares no
  network can be run under Seatbelt with the network off: section 13);
- a plugin with no program runs nothing, and is safe to install whatever its
  author.

Sandbox backends are held to more: before one is offered, the app runs probes
through it (the network reached when not allowed, your home folder read, a
write outside the workspace, limits ignored), and one that fails isn't offered.

## 10. Installing, trusting, updating

**From where:**

- a plugin index (**Browse plugins…**): QwO's own (`index/plugins.json` in
  its repository) and any others you add. Each version it lists names its
  archive and that archive's SHA-256; the app downloads it, refuses it if its
  SHA-256 isn't the index's, and shows its install page, saying which index it
  came from. Once a day (if you leave that on, and have plugins installed from
  an archive) the app checks the indexes for newer versions and says so;
  nothing is installed by itself;
- a release archive (`.zip`, `.tar.gz`, `.tar.xz`) you downloaded: the app
  shows its SHA-256 and installs it only if you say yes;
- a folder on this Mac, for development: it stays where it is, isn't pinned,
  and is marked "development" everywhere it shows. Installing it allows what
  its `plugin.json` asks for; if that later asks for more, the plugin is off
  (the list names what) until **Allow what it asks for…** shows its install
  page again. An index's version of the same plugin is offered as **Switch
  to …**, which replaces the development entry and leaves the folder alone.

**The install page** shows, before anything runs: name, author, version,
license, source, what it contributes (and what this app version will skip),
its permissions in plain words, the outside apps it talks to, downloads,
warnings, and whether it has a program.

**Off until turned on.** A plugin installs turned off. Its switches (if any)
start off too. Plugins that come with the app (in the app's own `plugins/`
folder, signed with it) would be the exception: they start on, can be turned
off, and can't be removed. None does: the Reverse engineering plugin, which
did for a while, is developed in a repository of its own like any other.

**Presets stay yours.** A server you add from a plugin's preset is saved in
your MCP servers like any other. Its `${PLUGIN_DIR}` and `${PLUGIN_DATA}`
are kept as `${PLUGIN:<id>}` and `${PLUGIN_DATA:<id>}`, so it still finds the
plugin's files if the app or the plugin moves. Turning the plugin off stops
the preset being offered; it doesn't remove servers you made from it.

**Pinned.** At install the app records the SHA-256 of every file in the
plugin's folder. They are checked when the app starts and before the program
starts. If one changed, the plugin is turned off, saying which file.

**Updates** are never automatic. The app can say one is out. Updating shows
what changed in the manifest: new permissions, new outside apps, new
contributions. New permissions are asked for again. You can go back to the
version before.

**Removing** deletes the plugin's folder and asks whether to keep its data.

**Showing whose it is.** Anything a plugin adds is labelled with it: a panel's
title, a command in the list, a tool server on the start page, a run card
("⚠ Sandbox: Windows VM — plugin windows-vm 0.3 by …"). Plugins from this
app's own GitHub owner are labelled first-party; that says where it comes
from, not that it was audited.

## 11. Versions and compatibility

- **The plugin API** (`api` in the manifest): `0.x` while in preview, where a
  new 0.x may break plugins (the app refuses one whose `api` it doesn't
  support, saying which it needs). At `1.0` it freezes, and from then on only
  grows: new kinds, new kind versions, new events, new requests, new
  permissions, new widgets.
- **A breaking change after 1.0** is made as a new version of that one kind
  (`panel` 2), and the app keeps supporting the old one for at least a year.
- **The manifest format** (`manifest`) changes only if the file itself must
  change shape. Unknown keys are already ignored, so that should be rare.
- **Plugins** use semantic versioning, and say which app versions they work
  with (`app`).

## 12. What stays in the app

Not pluggable, so every plugin can rely on them:

- the chat itself, saving and continuing chats;
- approvals: the cards, Allow once / Always / Allow all, and what a run may do;
- model providers (until a `provider` kind exists, after 1.0);
- the three built-in sandboxes (Apple containers, Docker, Seatbelt) and the
  three emulation switches;
- settings, the data folder, and the plugin system itself.

## 13. Decided, and still open

Decided while building phases 1 to 3:

- Version 1 of every kind but `provider` is in
  [plugin-protocol.md](plugin-protocol.md), with the first widget set.
- Plugins are on or off for the whole app; chat presets and the start page
  choose what a chat uses.
- The Python library exists (`sdk/python`, `aiconsole_plugin`), with a
  harness that runs a plugin as the app does and the backend probes. Plugins
  don't need it: the protocol is the contract.
- A program must not write in its own folder (it is pinned); Python
  programs get `PYTHONDONTWRITEBYTECODE=1`.
- Plugins' sandboxes are never part of Automatic: they are used only when
  chosen in Settings → Sandbox.

Still open:

- More widgets for panels and cards (graphs, a disassembly view).
- Running plugin programs under Seatbelt when they declare no network or
  files.
- Signed releases, and the plugin API frozen at 1.0.
- The Windows VM and macOS VM sandbox plugins.

## 14. Phases

| Phase | Work |
|---|---|
| 0 | **Done.** Inside the app: each sandbox is a `Backend` in `python/sandbox.py` (`BACKENDS`, `AUTO_ORDER`), and what a run may ask for goes by what its backend can do; `include/Contributions.h` is the one place the app takes presets, systems and switches from; the switches are data (`python/sandbox_switches.json`) |
| 1 | **Done.** Manifest, `plugins.json`, the loader (`include/Plugins.h`), Settings → Plugins (`PluginsPanel`), installing from an archive or a folder, pinning, updates and going back, clashes; the kinds that are nearly free (`tool-server`, `system`, `switch`), fed in through `include/Contributions.h` and, for the code runner, `--plugin`. Ghidra and HexStrike moved from the built-in presets into the first-party Reverse engineering plugin, which then moved out of the app into a repository of its own. Servers that need a plugin are marked on the start page. |
| 2 | **Done.** The program and the protocol (`docs/plugin-protocol.md`; `include/PluginHost.h`: the handshake, timeouts, restarts, every request checked against its permissions), events, outside apps (`app/check`, `app/start`), and the kinds `command`, `file-action`, `chat-preset`, `panel` (drawn by `PanelView`), `card` and `settings`. The Reverse engineering workbench (its own repository) is built with them: a findings notebook kept across chats, Findings, Ghidra and Hex panels, `/finding`, `/report`. The Python library, `sdk/python` (`aiconsole_plugin`), with its harness and check CLI. |
| 3 | **Done** but for the two VM plugins. `sandbox-backend`: a plugin's sandbox is offered in Settings → Sandbox once it passes the probes for its files as they are; the code runner drives its program (`PluginBackend` in `python/sandbox.py`, jobs through `python/plugin_job.py`). `sdk/examples/seatbelt-box` is the reference. The Windows VM and macOS VM plugins are left for later (their GitHub issues are drafted). |
| 4 | **Done** but for signing and API 1.0. Plugin indexes (`include/PluginIndex.h`; QwO's own is `index/plugins.json`): Settings → Plugins → **Browse plugins…** (`PluginBrowser`) lists them, installs and updates with the SHA-256 checked against the index, and keeps which indexes to use; a daily check for newer versions of installed plugins. The Reverse engineering plugin is the first listed, from its own repository (`gavcs/QwO-Reverse-Engineering`). Still to come: signed releases, and freezing the plugin API at 1.0. |
