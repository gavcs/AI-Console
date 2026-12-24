# Tests

Headless, end-to-end checks. They drive the **real** widgets and the **real**
`python/` backends; only the model server and the `claude` CLI are replaced by
stand-ins. No model, login or network is needed, and nothing of yours is read
or written: settings go to a separate "AI Console Test" organisation and
sessions to a temp folder.

## Run

```sh
make test
```

That builds `bin/chat_driver` and `bin/session_driver` from the app's own
objects and runs `tests/run_tests.sh`. You can also run the script directly
against existing drivers: `bash tests/run_tests.sh bin/chat_driver`.

Requires the same toolchain as the app (Qt 6 via Homebrew, `clang++`) plus a
`python3` with the requirements installed (`pip install -r requirements.txt`).
`SHOTS=<dir> make test` keeps a screenshot of each step of the walk-through.

## What's here

- **`run_tests.sh`** — generates fixtures, runs everything below, and asserts
  on what the stand-ins were sent and on what was saved.
- **`chat_driver.cpp`** — constructs a `ChatPage`, starts a backend, attaches
  files, types a prompt, presses Enter, and saves a screenshot. Flags:
  `--cfg <session.json>` (required), `--attach <file>` (repeatable),
  `--prompt <text>`, `--shot <png>`, `--backend claude`,
  `--replay <messages.json>`. The flag is `--cfg`, not `--session`: Qt reserves
  `-session` and would swallow it.
- **`session_driver.cpp`** — walks the real `MainWindow` by clicking its
  widgets: start a chat with the local model, leave it, continue it with Claude
  Code, pick another Claude model and then the local model again in the chat's
  model picker, move the effort scale, stop a reply half-way, run a script,
  filter the session list, then create a second window (an app restart) and
  reopen both sessions. It also checks the settings (the default providers,
  reading a settings.json from before providers, the presets, how the server
  command is built), the delegate server added for workers, the setup window,
  the Appearance tab, moving data from older builds, and, with throwaway
  services on free ports, that closing the window stops what the app started.
  Flags: `--script <file>`, `--shots <dir>`.
- **`backend_checks.py`** — starts `agent.py` and `claude_agent.py` the way the
  app does (JSON lines on stdin/stdout) and checks stopping a reply, how
  reasoning is reported, changing the model and the effort level between
  messages, and what ends up in the saved conversation.
- **`delegate_checks.py`** — drives `python/mcp_delegate.py` (the workers' MCP
  server) over stdio against two fake model servers: listing workers,
  delegating a task and reading its result, a slow job seen running and then
  done, the job limit, cancelling, errors (unknown worker, unreachable worker),
  and that no worker's API key ever shows up in a result or the log.
- **`sandbox_checks.py`** — the code runner. The sandbox itself
  (`python/sandbox.py`): code runs and its output comes back; no interpreter
  (Python, sh, bash, Perl, Node) can read the home folder or a folder outside
  its workspace; no network unless the run allows it (against a listener on
  127.0.0.1); a folder only when given one, never the whole home folder; none
  of the app's environment; the time and memory limits; a detached process
  stopped with its run. The MCP server (`python/mcp_sandbox.py`) over stdio,
  with a stand-in for the app answering in the approvals folder: allow, deny,
  a withdrawn request, every permission listed in a request, "always for this
  chat" (runs asking for no more than was granted go ahead), Allow all, and
  that a folder or root in Docker always asks; root and powers refused in
  Seatbelt, and an unknown power refused; installs (`install_tools`): only plain
  package names, root and the network for the install only, kept in the
  chat's box (a layer in an Apple container, an image of its own in Docker)
  that later runs use as you without the network, refused in Seatbelt, and
  asking even after Always; the chat's shell (its folder and exported
  variables kept, never the run's own marker); background jobs (output as it
  comes, Stop, exit codes, a copy of the box, refused in Seatbelt); a box reset
  told to the model; systems (the app's list and the user's own, ones that
  aren't safe left out, full image names, each system's own package manager
  and box, sh where there is no bash, the shell's state in bash and POSIX sh,
  the System line on a card, a system set for the chat that the model can't
  change, refused in Seatbelt); emulation (an Intel run asks the helper for
  the image's Intel variant with a box of its own, an Intel-only system always
  runs as Intel, refused without Rosetta, in Docker and in Seatbelt, the CPU
  line on a card, an unknown CPU pointed to QEMU); Windows programs (Wine's
  system: its variables, what it needs before a run, its install and run hooks,
  and that a system's variables, needs and hooks are checked); emulation
  being opt-in (off at first, Intel runs and Intel-only systems refused while
  Intel is off, emulator and Wine installs refused while theirs is off, QEMU's
  disk tools and Samba's winexe let through, list_systems saying what is off);
  the sandboxes as backends (a new one, standing in for a plugin's, registered
  and used for runs, systems and root with nothing else changed, and what it
  can't do said by its name); a plugin's systems and switches read from the
  folders the app passes (a broken or newer-version one left out).
  The chat page's cards (the
  permission lines, Always, Allow all, Ask again, an install's card, the box
  and Reset box, the System picker and its note to the model, systems greyed
  while their emulation is off, folding) and Settings → Sandbox (its switches,
  Windows needing Intel, what is saved, the server's --extras; the switches read
  from sandbox_switches.json, and what a system needs from them) and plugins
  (none comes with the app; one that would is on, offered and can't be
  removed; a server that needs a plugin, and the Ghidra bridge's old path
  saying the plugin is missing or off and running it once it is on; a
  folder read for development, an archive unpacked, installed off from the
  install page, turned on to add its system, switch and preset and reach the
  code runner, a changed file turning it off, clashes, an update asking for
  more and Go back a version, manifests and archives that are refused, Remove
  keeping its storage), plugins' programs (the plugin host: the handshake and
  what it gives, calls, errors, timeouts, junk lines, chats, the workspace and
  nothing outside it, permissions refused by name, outside apps checked and
  started after asking, the Plugins tab and its panels, slash commands, run
  commands' outcomes, a note sent with the next message, file actions on an
  attachment, cards, events, chat presets, settings, crashes and restarts, a
  handshake asking too much; with tests/plugins/host-tester, which speaks the
  protocol by hand) and plugins' sandboxes (Check runs the probes; offered and
  given to the code runner only once passed, again after a change) and plugin
  indexes (reading one, QwO's own, Browse plugins listing and installing with
  the SHA-256 checked and the index remembered, an update offered and said in
  the Plugins tab, a wrong SHA-256 refused; with `QWO_NETWORK_TESTS=1`, the
  Reverse engineering plugin installed from GitHub as QwO's index lists it)
  are checked in
  `session_driver.cpp`. Docker and Apple containers are checked through
  stand-ins: **`fake_docker.py`** (the `docker` CLI: records each command line,
  runs the program on this Mac) and **`fake_vm.py`** (the `aiconsole-vm`
  helper, likewise, and its kernel download): what each run is given (no
  network, limits, user id, mounts, and exactly the powers it was allowed: in
  Docker a power means root with only that power), the order Automatic tries them in, and
  what is said when one can't be used. Neither starts a container or a VM.
- **`sdk_checks.py`** — the plugin library (`sdk/python`, `aiconsole_plugin`):
  the protocol's framing and handshake, concurrency, errors, timeouts, every
  widget, outcomes, calls to the app, manifests good and refused, the check CLI
  on the examples, and the sandbox probes (seatbelt-box passes them all;
  tests/plugins/leaky-box fails those it should).
- **`runtime_driver.cpp`**, **`runtime_checks.sh`** — the Python runtime the app
  downloads on first run (`Runtime.h`), against a local web server: a good
  install, reinstalling over one (through a redirect), a wrong checksum, a 404
  or refused connection, a Python that can't import the packages, a broken
  archive, cancelling, and that a failure leaves no files and the old install
  in place.
- **`fake_model.py`** — a stand-in for an OpenAI-compatible model server. It
  answers `/v1/models` and streams a reply to `/v1/chat/completions`, writing
  the request body (and its headers) to a capture file. A message containing
  "slow" is answered one word at a time for ten seconds, so a test can stop it.
  Requests for the model `strict-model` are refused if they carry any field
  beyond the plain OpenAI ones, as a strict server would.
- **`fake_claude.py`** — a stand-in for the `claude` CLI, speaking enough of
  Claude Code's stream-json protocol for a turn with reasoning, a tool call and
  an answer; it records its command line and everything it was sent. "hidden"
  in a message makes it reason without sending the text, "slow" makes it
  interruptible, and `FAKE_CLAUDE_OLD=1` makes it refuse `--thinking-display`,
  `--effort` and a model change, like an older Claude Code.

## Overrides the app honours (used here)

| Variable | Effect |
|---|---|
| `AI_CONSOLE_PYTHON_DIR` | Where `python/` is (the drivers don't live in `bin/` next to it in every layout). |
| `AI_CONSOLE_SERVER_PORT` | Talk to a model server on this local port instead of the one in Settings. |
| `AI_CONSOLE_CLAUDE` | The `claude` program to run. |
| `AI_CONSOLE_HISTORY_DIR` | Where sessions are saved. |
| `AI_CONSOLE_DATA_DIR` | The app's data folder (settings, MCP servers, working files); `run_tests.sh` points it at a temp folder. A driver started without it (or without `AI_CONSOLE_HISTORY_DIR`) makes a temp folder of its own (`temp_data.h`), so running one by hand never touches your own data. |

## Coverage

- **Attachments**: text files inlined, binaries referenced by path, images as
  `image_url`; a small image sent unchanged, a large one (2400×1600) scaled to
  a 1568 long edge; text-only messages flattened to one string.
- **Claude Code backend**: the session's MCP servers translated into Claude
  Code's config; Claude Code started with only those tools and no permission
  bypass; a full turn through the real `ChatPage`; attachments sent as content
  blocks.
- **Stopping a reply** (both backends): it stops promptly, what was written is
  kept and shown to the model next time, and the chat carries on.
- **Reasoning**: Claude's reasoning summary is passed on as thinking; reasoning
  without text is still reported; a Claude Code without `--thinking-display` is
  started without it.
- **Model and effort**: a chat's model changed from the chat page, within a
  backend (handed to the running agent) and across backends (the other agent
  takes over the conversation); the effort level sent to a local server as
  thinking fields, dropped again for a server that refuses them, and passed to
  Claude Code as `--effort` with the conversation resumed; a message waiting
  for a model server that is still starting; the level kept with the saved
  chat.
- **Closing the app**: a service started from the app is stopped, one that
  was already running is not, and a model server is stopped together with the
  processes it started.
- **Saved sessions**: `history.py` (saving, repairing a cut-off turn, keeping
  private keys from the model); the walk-through; that Claude Code is handed
  the local model's turns and the local model is handed Claude's, tool call
  included; that a script run's output and exit code are saved.
- **Settings**: the defaults (Claude Code and a local server); an older
  settings.json becomes providers; a provider added from a preset gets its
  address, command and model; `{model}` and `{port}` are substituted one
  argument each; the chosen Python runs the agent and scripts; an API key is
  sent as a Bearer token; sessions saved before providers find theirs.
- **Providers and workers**: the walk-through moves a chat between providers
  (a local server, Claude Code) from both pages; with workers, the session gets
  the delegate MCP server and the workers' keys go to a file only you can read,
  never into the session config.
- **First run**: the setup window keeps the providers ticked, with their keys;
  the runtime download is checked as above.

## Extending

`run_driver` in `run_tests.sh` leaves the captured request at `$TMP/cap.json`
and a screenshot at `$TMP/shot.png`. Add a scenario by calling it with
different `--attach` files and a `check_capture` block (its `uc` is the last
user message's `content`; `img_dims(data_url)` decodes PNG/JPEG dimensions).
For the window as a whole, add steps to `session_driver.cpp`; for a backend's
protocol, add a check to `backend_checks.py`.

Waiting is done by pumping the event loop until a condition holds (the input
is enabled again, a process has finished), not by fixed sleeps.
