# QwO

Q(c)onsole, :3 QwO. (*Q-wow*)

## Prelude

Claude models have been a pain to work with to get help with a lot of the cyber tooling
I use due to the nature of it. I also wanted to be able to use a front end framework to
get some experience with it. Due to Claude giving me access to fable without paying
for usage credits for a week and a project deadline coming up that I wanted to be able to
use this idea for, I opted to use Fable 5.2 to write this for me.

This is not the end of the project as I hope to improve it and iron out all of the details
to both add much more functionality and make it nicer to use. It looks slightly clunky as
of now, but it works. The idea is that I can choose whichever model/provider I want
based on what I have access to, including open source models. MacBook Pros have a lot
of memory, which makes running LLMs on them somewhat feasible depending on the size. Further
testing needs to be done to determine the usefulness of a locally running model when
attempting to run more difficult tasks, but it's worked well for the tasks I've run so far.

The big test will be to see if I can get it to help me build a ROP chain for my binary
exploitation class. Regardless, this will help.

*Where does this go from here?*

I'm going to be fixing the appearance, making this work on Linux, and then greatly
expanding the functionality of the MCP controls. The current dashboard is nowhere near
where it should be, but it at least works in maintaining the health of the MCP servers
as well as running and stopping them when they're no longer needed (including when the
application is shut down). The dashboard will also serve as the way to manage the models
running locally. It's important to note that this can manage remote MCP servers, and I
would like to expand that to include models hosted by the user on other machines (such as
a remote server over a tailnet, for example).

## Details

A macOS desktop console for running a model with [MCP](https://modelcontextprotocol.io) tools.
Pick who answers (a local model behind any OpenAI-compatible server, or Claude
Code), tick the MCP servers it may use, then chat or run a Python script.

- **Any local model server**: vllm-mlx, mlx-lm, Ollama, LM Studio, llama.cpp, or
  anything else that speaks the OpenAI API. The app can start the server for you
  and shows its log.
- **Claude Code as a backend**: the same chat, answered by the `claude` CLI with
  your existing login and no API key.
- **MCP servers, local or remote**: add them from a form, a preset, or the JSON
  snippet from a server's README. A server that needs a background service
  (also on another machine, over ssh) gets a status light and a Start button.
- **Saved sessions**: every chat and script run is kept and can be reopened.
  Leave a conversation, come back to it, or continue it with a different model
  or different tools.
- **Model and effort per conversation**: swap who answers from inside the chat
  (one local model for another, Claude Fable 5.2 / Opus 5.5 / Sonnet 5.5 /
  Haiku 5.5, or between the two kinds), and set how hard it thinks on a scale.
- **Tidy exit**: closing the app stops what it started: the model server, the
  agent and its MCP servers, services and ssh tunnels.
- **Everything visible**: model server, ssh tunnels, agent and scripts each
  have a live log.

![The start page](docs/start.png)

![A chat that used Claude Code, then a local model](docs/chat.png)

## Install

Download `QwO-<version>-universal.dmg` from the releases, open it and
drag **QwO** into Applications. It runs on macOS 12 Monterey or later,
on Apple Silicon and Intel Macs.

The download holds only the app. The first time it starts, a setup window asks
who should answer (see [Providers](#providers)): Claude Code, OpenAI, the
Claude API, a model server on this Mac, or another OpenAI-compatible API. It
checks each key or server as you go. It then fetches the one other thing the
app needs: a Python with the MCP client installed (about 35 MB, once, into the
app's data folder), unless you point it at a Python of your own. Everything
can be changed later in **Settings**, and **Settings → Providers → Set up
again…** opens the window again.

What the app talks to stays outside it: for Claude Code, the `claude` CLI,
installed and logged in (see [Claude Code](#claude-code)); for a local model,
a model server.

A release that is not notarized by Apple opens with a warning the first time:
macOS says it cannot check the app for malicious software. Open it anyway
from **System Settings → Privacy & Security → Open Anyway**, once.

### Updating

Once a day QwO asks GitHub for its newest release (never a draft or a
pre-release), sending nothing but the request; **QwO → Check for Updates…**
asks at any time. When one is out, a line at the top of the window says so,
with **What's new** and **Update**. Updating:

1. downloads the new DMG and the release's `SHA256SUMS` into the data folder's
   `updates/`, and checks the DMG's SHA-256;
2. opens the DMG read-only, copies QwO out beside the app you have, and checks
   its signature, its bundle id and its version (and, once QwO is signed with a
   Developer ID, that it's from the same developer);
3. when you quit (or **Restart now**), puts it in place of the old one. The
   old one is kept until the new one has started, and with Restart now it is
   put back if the new one doesn't start.

**Settings → Programs and folders** has "Check once a day for a newer QwO" (on)
and "Install updates automatically" (off: on, steps 1 and 2 happen by
themselves and step 3 at quit). QwO can't update itself when it runs from its
disk image, from macOS's temporary copy (App Translocation: move it to
Applications first) or from a folder you can't write to; it says so and offers
the releases page. A development build doesn't update itself.

## Quick start (from source)

You need macOS, the Xcode command line tools (`xcode-select --install`),
[Homebrew](https://brew.sh) and Python 3.10 or newer.

```zsh
git clone <this repository> && cd <its folder>
brew install qt                                  # Qt 6
python3 -m pip install -r requirements.txt       # the MCP client used by the agent
make run                                         # builds bin/ai_console and starts it
```

Then, in the app:

1. **Providers.** The setup window opens on the first start; pick who should
   answer. A development build has no Python to download, so it uses
   `python3` (with the requirements installed). See [Providers](#providers).
2. **MCP servers.** On the start page, **MCP servers → Add… → New MCP
   server…** and pick a preset (`files` is a good first one: read-only access
   to your home folder), or paste a snippet with **Import JSON…**.
3. Choose a **Provider** and one of its models, and press **Start**.

If something needed is missing (Python can't import `mcp`, the server command
isn't installed), the start page says so at the top.

`CMakeLists.txt` is kept in step for IDE use
(`cmake -B build -DCMAKE_PREFIX_PATH="$(brew --prefix qt)" && cmake --build build`);
the tests are run through the Makefile.

## Providers

A provider is who answers: **Claude Code**, or an **OpenAI-compatible chat
API**, which may be a cloud service (OpenAI, the Claude API, …) or a model
server on this Mac. Set up as many as you like in **Settings → Providers**
(the setup window fills it on the first start). On the start page you pick a
provider, and the **Model** box offers only that provider's models; in a chat,
the model picker lists every provider's models under its name, and switching
provider carries the conversation over.

Each API provider has an address, an API key if it needs one (kept in
`settings.json`, which only you can read), the models to offer (**Get
models…** asks the provider and lets you tick the ones you want), and for a
server on this Mac, the commands that start and stop it. **Add…** starts from
a preset:

| Preset | Address | Start command | Model looks like |
|---|---|---|---|
| vllm-mlx (default) | `http://127.0.0.1:8000/v1` | `vllm-mlx serve {model} --enable-auto-tool-choice --tool-call-parser auto --port {port}` | `mlx-community/Qwen3.5-9B-MLX-4bit` |
| mlx-lm | `http://127.0.0.1:8080/v1` | `mlx_lm.server --model {model} --port {port}` | `mlx-community/Qwen3.5-9B-MLX-4bit` |
| Ollama | `http://127.0.0.1:11434/v1` | `ollama serve` | `qwen3:8b` |
| LM Studio | `http://127.0.0.1:1234/v1` | `lms server start --port {port}` | whatever is loaded |
| llama.cpp | `http://127.0.0.1:8080/v1` | `llama-server -hf {model} --jinja --port {port}` | `ggml-org/gemma-3-4b-it-GGUF` |
| OpenAI | `https://api.openai.com/v1` | none (needs a key) | pick with *Get models* |
| Claude API | `https://api.anthropic.com/v1` | none (needs a key) | `claude-sonnet-5-5` |
| Other | any URL | none | — |

- `{model}` is the model chosen on the start page; `{port}` and `{host}` come
  from the address.
- With no start command the app starts nothing and only shows whether the
  address answers. Use that for a server you start yourself, or one on another
  machine. An **API key** can be given for a server that wants one.
- A server started with *Start server* is stopped when the app closes (see
  [Closing the app](#closing-the-app)). The **stop command** is only for a
  server that keeps running after its start command has returned, as LM
  Studio's does (`lms server stop`).
- A start command with `{model}` in it serves that one model. When a chat
  moves to another local model, a server started from the app is started again
  with the new one, and the chat's next message waits until it answers.
- The **Models** list is what the Model box offers; anything else can be typed
  there. When a server is running, the models it reports are added.
- The commands and model names above are starting points. Check your server's
  own documentation, in particular for what it needs to make **tool calls**
  work (a model that supports them, and for some servers a flag such as
  `--jinja`). Without tool calls a chat still works, but MCP tools are not used.

The **Claude API** preset uses Anthropic's OpenAI-compatible endpoint with a
Developer API key, billed per use. Anthropic offers that endpoint for trying
and comparing models, and some features (such as showing Claude's reasoning)
are not available through it; Claude Code is the fuller way to use Claude here,
and the Claude API is handy as a [worker](#workers).

**Settings → Programs and folders** sets which **Python** runs the agent (left
at `python3`, that is the app's own; or point it at a virtual environment's
`python`), where the **claude** CLI is, and the folder generated scripts go
to.

## Workers

A session's model can hand tasks to other models: the **Workers** box on the
start page lists them (Claude Code's models, or any API provider's; **Add worker**
adds one that is not a worker yet, and a model can be a worker only once). The model
then gets five tools from a small MCP server the app adds
(`python/mcp_delegate.py`): `list_workers`, `delegate` (start a task on a
worker), `job_result` (wait for one job, up to two minutes per call),
`next_result` (wait for whichever job finishes first) and `cancel_job`. A task
runs in the background, so the model can hand out several and take the results
as they come. Four run at once; more wait in a queue (up to 20) and start as
others finish. Each worker runs its task as its own agent, with the same MCP
servers as the session. So Claude Code can, for example, plan the work and
have an OpenAI model or a local model do parts of it.

`list_workers` also says what each worker is suited to, and how long its last
jobs took, and asks the model to match tasks to workers: demanding work to the
strongest (Opus: hard reasoning and design; Sonnet: most coding and analysis),
small, well-defined work to Haiku or to a small local model (judged by the size
in its name, e.g. the 9B in `Qwen3.5-9B`), whose answers it should check.

The model also chooses how hard each task is thought about: `delegate` takes an
`effort` (`off`, `low`, `medium`, `high` or `max`). `off` switches a reasoning
model's thinking off, for lookups, conversions and short rewrites (on a 9B local
model this cut a haiku from about a minute to a second); `high` or `max` is for
tricky reasoning. Claude Code cannot switch its thinking off, so `off` is its
lowest level there. Left out, a worker thinks as it usually does. Results say
the effort they ran with, and how long they waited in the queue.

Each worker's row shows whether its model server answers. For a local server
that is not running, **Start server** next to it starts it with that worker's
model (the provider's start command); once it runs, the button shows the
server's log. **Start** asks first if a worker's server is down, and a task
given to such a worker fails with a message saying so.

A Claude Code worker runs each task as its own `claude -p`, on your Claude
login, with the session's MCP servers and none of Claude Code's own tools. So
Claude can hand work to Claude too, for example Opus planning and Haiku or
Sonnet doing the parts. Tick **Sub-agents** on a Claude Code worker to let it
split a task among Claude Code's own sub-agents (Claude models, one level deep:
they cannot start more); each one uses your Claude plan too, so it is off at
first. A worker never gets the delegate tool itself, so it cannot hand tasks
on to other workers.

Claude Code's own subagents can only run Claude models, which is why workers go
through an MCP tool rather than through Claude Code itself.

While jobs run or wait, a line at the end of the chat says so (which worker,
for how long, how many wait), after the reply too; clicking it opens the
**Active** tab. Each job's card there (and on **Workers**) has **Progress and
details**: the whole task and the context the model gave it, each step the
worker has taken so far (what it wrote, its tool calls and their results), what
it is writing now, and then its answer or why it ended. **Stop** ends a job
there and then, the worker's `claude` or `codex` included, and the model is
told that you stopped it. A job's details are kept next to the status file, in
`jobs/<id>.json`.

In a Codex chat, the delegate server is started once for the whole chat and
Codex reaches it over HTTP (on 127.0.0.1, at an address with a random path):
Codex starts its MCP servers anew for each message, and the jobs would
otherwise end with the message that started them.

## Claude Code

Choose the **Claude Code** provider on the start page. The chat works the same way,
but replies come from the `claude` CLI, so no model server is needed.
[Install Claude Code](https://claude.com/claude-code) and log in once from a
terminal (`claude`, then `/login`). **Claude model** lists every version by
name and number, newest first in each family: Fable 5.2, 5.1 and 5 (these need
usage credits on a Claude plan), Opus 5.5, 5, 4.8, 4.7, 4.6 and 4.5 (deprecated,
retiring January 22, 2027), Sonnet 5.5, 5 and 4.6, and Haiku 5.5 and 4.5. Each
is pinned to exactly that model; any other model name or alias (`opus`,
`sonnet`, …) can be typed, and left empty, Claude Code uses its default.

- **Tools.** Claude gets the MCP servers in the session and nothing
  else: Claude Code's own tools (shell, file editing, web) are switched off,
  and MCP servers configured in Claude Code itself are not loaded. Nobody can
  answer a permission prompt from the chat window, so the session's MCP tools
  are approved up front and anything else is refused.
- **Reasoning.** By default Claude Code only reports *that* Claude is
  reasoning, not what. The app asks it for a summary of the reasoning and shows
  that in the same collapsed *Thinking* block a local model's reasoning gets.
  With a Claude Code version that can't provide it, the block still appears
  ("Thought for N s · reasoning not shown").
- **Where it runs.** In its own empty folder (`claude_workspace` in the app's
  data folder), so no project's `CLAUDE.md` is picked up. Claude Code keeps its
  own copy of each conversation there, which is what lets a chat be resumed
  exactly; deleting a session in the app does not delete that copy.
- `claude` is looked for on the `PATH`, in `~/.local/bin` and `~/.claude/local`,
  then inside the VS Code extension. Settings can point at another one.
- Python scripts always use an API provider.

## OpenAI Codex

Codex is to the OpenAI API what Claude Code is to the Claude API: the `codex`
CLI with your ChatGPT login, no API key. Install it (`npm install -g
@openai/codex`), sign in once from a terminal (`codex login`), then add it under
**Settings > Providers > Add > OpenAI Codex**. Its models are the ones Codex
lists for your account, then the older ones it still runs but no longer lists
(marked "older"); empty uses Codex's default. Effort is Codex's reasoning
effort, low to ultra; a model without a level gets the nearest one below it.
**Persistent (runs for hours)** is a box of its own, next to the effort, shown
only for a model that has the mode (GPT-6.3-Astra): the model works on one task
for hours, up to a day or two, iterating and testing without waiting for new
prompts, and the reply stays open meanwhile (Stop ends it). It is off for every
new session and kept only with the chat it was ticked in, so it is never turned
on by sliding the effort too far.

- **One run per message.** Each message is a `codex exec` run; the next one
  continues the same Codex thread (`codex exec resume`), so Codex keeps the
  whole conversation. The app saves it too, as for any chat, so it can be
  carried on with another model.
- **Tools.** The session's MCP servers, approved up front (nobody can answer an
  approval from the chat window). Codex's own shell, ChatGPT apps, browser,
  computer use and web search are switched off; it runs in a read-only sandbox,
  in its own empty folder (`codex_workspace` in the app's data folder), and none
  of your `~/.codex/config.toml` is read.
- **Usage.** The panel's Usage section shows your ChatGPT plan's windows (how
  much is used, when it resets) as Codex records them after each reply, and the
  tokens each reply used.
- **As a worker.** Codex can be a worker too (one `codex exec` per task, not
  kept in Codex's history), with **Sub-agents** for Codex's own.
- `codex` is looked for on the `PATH`, then in `/opt/homebrew/bin`,
  `/usr/local/bin`, `~/.local/bin` and `~/.npm-global/bin`.

## MCP servers

No server is built in. Servers live in `mcp_servers.json` in the app's data
folder and are managed from the start page. The **MCP servers** box lists only
the ones in the session, one line each: the name, where it runs (a list when it
can run in more than one place), whether its service is up, **Start**/**Log**,
**Edit** and **✕** (leave it out of the session; it stays set up). **Add…**
has the rest:

- your other servers, to put one in the session;
- **New MCP server…**, a form whose "Start from" offers the presets in
  `presets/` (edit hosts and paths before saving); a new server joins the
  session;
- **Import JSON…**, for the configuration snippet most servers publish in
  their README;
- **Edit a server**, for one that is not in the session (to change or delete
  it).

Changes are saved immediately and survive restarts.

### File format

The file uses the same `mcpServers` layout as other MCP clients:

```json
{
  "mcpServers": {
    "files":  { "command": "python3", "args": ["${APP_PYTHON}/mcp_files.py", "--root", "${HOME}"] },
    "search": { "type": "http", "url": "https://example.com/mcp",
                "headers": { "Authorization": "Bearer ..." } }
  }
}
```

`type` is `stdio` (default when there is a `command`), `http` (streamable
HTTP) or `sse`. Values may use `${HOME}` and `${APP_PYTHON}` (this project's
`python/` folder).

Two optional additions are specific to this app:

**`service`** — the server needs a background service running first. The row
gets a status light and a Start button.

```json
"service": {
  "host": "user@build-box",      // ssh destination; leave out for "this Mac"
  "port": 8089,                  // port the service listens on, on that machine
  "localPort": 18089,            // remote only: port on this Mac forwarded to it
  "start": "ghidraRun",          // optional: shell command that starts it there
  "healthPath": "/",             // optional: HTTP path used to check it is up
  "infoPath": "/mcp/instance_info",   // optional: printed in the log once up
  "logFile": "~/service.log",    // optional: new lines are copied into the log
  "hint": "..."                  // optional: shown if it isn't up after a minute
}
```

The service must answer HTTP on its port. `${SERVICE_URL}` and
`${SERVICE_PORT}` in the server's command, URL, environment or headers stand
for where the service is reached on this Mac. For a remote service, Start
opens **one ssh connection** that starts the service if needed, forwards the
port, and shows the log; nothing has to be installed on the remote machine
beyond ssh access with a key. Stop closes the watcher (and the tunnel) and
leaves the service running. Closing the app is different: a service that was
started from the app is stopped with it, also on the remote machine, while
one that was already running when you pressed Start is left alone.

**`locations`** — the same tool can run in more than one place, and the start
page offers a dropdown. Each entry is a server entry of its own plus an `id`
and a `label`:

```json
"ghidra": {
  "locations": [
    { "id": "local",  "label": "Local",  "command": "...", "service": { "port": 8089 } },
    { "id": "remote", "label": "Remote", "command": "...", "service": { "host": "user@box", "port": 8089, "localPort": 18089 } }
  ]
}
```

Give each location its own port on this Mac (as above), so two can be up at
once and one is never reported as the other. The `ghidra` server of the
Reverse engineering plugin (below) is a complete example.

### Presets

| Preset | What it is |
|---|---|
| `files` | A small read-only files server that ships with this project (`python/mcp_files.py`): list, read and search under your home folder. |
Plugins add presets of their own, offered while the plugin is on (**Settings →
Plugins**) and marked with its name. The **Reverse engineering** plugin (its
own repository, `aiconsole-reverse-engineering`) has two:
[bethington/ghidra-mcp](https://github.com/bethington/ghidra-mcp) 7.x, with a
local and a remote location, and [HexStrike AI](https://github.com/0x4m4/hexstrike-ai)
on another machine over ssh (security testing tools: only point them at systems
you are authorised to test).

A server you add from a plugin's preset is yours: it stays in your list if the
plugin is turned off. Its row on the start page is marked ◆ (the tooltip names
the plugin), and says **⚠ needs the … plugin** when that plugin is off or not
installed. A Ghidra server set up before the bridge moved into the plugin
(`${APP_PYTHON}/ghidra_bridge.py`) keeps working: that path now runs the
plugin's bridge, wherever the plugin is installed.

For the Ghidra preset, the "service" is the GhidraMCP plugin inside a running
Ghidra; the location chooses *which Ghidra* the tools talk to. You need a
checkout of that repository on this Mac (the preset assumes `~/ghidra-mcp`; it
must be the same release as the plugin) and the GhidraMCP extension installed
in the Ghidra you want to use. Starting Ghidra on a remote machine needs
someone logged in at its desktop, since Ghidra opens its window there. The
remote location runs the bridge with `--tcp-only` so it never falls back to a
Ghidra that happens to be open on this Mac.

## Running code

Tick **Run code in a sandbox** (in the start page's MCP servers box, or under
**Run code** on the chat's Chat tab) and the model can run programs:
Python (the app's own, with its packages), bash, sh, zsh, JavaScript (if
Node is installed), Ruby and Perl. Its workers get it too. Nothing has to be
installed: the sandbox is macOS's own, **Seatbelt** (`sandbox-exec`, what the
App Store sandbox is built on), unless Apple containers are set up or Docker
is running.

**Apple containers.** On macOS 26 or later on Apple silicon, each run can get a
small Linux virtual machine of its own (Apple's
[Containerization](https://github.com/apple/containerization), through the
app's `aiconsole-vm` helper: nothing to install). Set them up once from a
chat's **Run code** section: **Set up Apple containers** downloads the Linux
kernel they boot (29 MB, checked against its checksum). Each language's image
(the same as Docker's, below) and the small init image are fetched the first
time they are needed; all of it takes about 300 MB on disk. A run then starts
in under a second, as your user id, with no capabilities, no new privileges, a
read-only system, a 256 MB `/tmp`, the VM's memory and CPUs as its limits, 64
processes, files of at most 200 MB, and only the chat's workspace (at
`/workspace`) and a folder you allow for a run (at its own path) shared in.
Nothing of this Mac is in the VM, not even its kernel, and no path in it names
your user name or the app's data folder. A run allowed the network gets it through macOS's own NAT for virtual
machines. On Automatic, Apple containers come first, then Docker if it is
running, then Seatbelt.

**Docker.** If you have Docker Desktop and it is running, runs use it instead:
each program runs in a container of a small official image for its language
(`python:3.13-slim`, `node:22-slim`, `ruby:3.3-slim`, `perl:5-slim`,
the Python image for bash and sh too, so they share a box; fetched the first time it is needed),
with no network, a read-only system, your user id rather than root, no Linux
capabilities, a 256 MB `/tmp`, the same memory, process and time limits, and
only the chat's workspace mounted, at `/workspace` (and a folder you allow for
a run, at its own path). It runs in Docker's Linux VM, apart from this Mac's system. The app
never starts Docker: when it is installed but not running, runs use Seatbelt
and the chat's **Run code** section offers **Start Docker**. **Settings →
Sandbox → Code runner sandbox** chooses Automatic (the default),
Apple containers only, Docker only (runs are refused while that one can't run
them) or macOS Seatbelt only. zsh always runs in Seatbelt. Each run's result
says which sandbox ran it, and why when a stronger one was not used.

**Sandboxes from plugins.** A plugin can add another place for runs (a
virtual machine, another computer). It is listed under **Sandboxes from
plugins** in Settings → Sandbox, and offered in the menu only after **Check**
has run code through it that tries to reach the network (this Mac and the
internet), read and write your files, outlast its time limit and see the
app's environment, and all of it failed. A change to the plugin's files means
it must pass again. It is never part of Automatic; chosen and then turned off,
runs are refused rather than run somewhere else. Its cards say whose sandbox
it is and how it isolates, as the plugin describes it.

**Every run asks you first.** The panel opens on its **Runs** tab, where the
run's card shows the program, what the model says it is for, which worker
asked (if one did) and everything the run asks for, one line each: the
sandbox, the network, who it runs as (you or root, and with which powers),
your files, and its limits. What is risky is in bold with ⚠. The run then gets
exactly that. Its buttons: **Allow once**, **Always for this chat**, **Allow
all** and **Deny**. The chat shows the run waiting too, at the end of the
conversation: what it is for, what it asks for (what is risky, and the
network), the start of its code, and **Allow once**, **Always for this chat**
and **Deny**, so you can answer it there; **Details on the Runs tab** opens
its full card. Once it has run,
the card says what it **ran with** (and how it was allowed), how it ended and
its output, and the chat's work shows one line for it. Each card folds under
its ▾ to its header (what it is, what it is for, how it ended). When you send a
new prompt, the runs so far fold away, except one you opened yourself and one
still waiting for you; a reopened chat shows earlier prompts' runs folded.

- **Always for this chat** lets later runs that ask for no more than this one
  go ahead without asking: Always on a run with the network grants the
  network, on one with `net_raw` grants that power, on one with a network
  scope grants those hosts, and so on.

**Network scope.** A run can ask for only the hosts it needs (`pypi.org`,
`*.pythonhosted.org`, `github.com:22`, `10.0.0.0/24`) instead of the whole
network, and the model is asked to. Its card lists them. The run then gets no
network of its own, only QwO's proxy on this Mac, which lets HTTP and HTTPS
(and anything sent through `CONNECT`) reach those hosts and refuses the rest.
The proxy looks names up itself and refuses one that points at this Mac or
your local network unless the scope names that address. `*.name` is the name
and everything under it; ports are 80 and 443 unless the entry names others.
Every connection, reached or refused, is in the run's report ("network:
reached pypi.org (3); refused example.com (1)") and in the chat's
`network.jsonl` beside its workspace. Programs that ignore `HTTP_PROXY`
(`nmap`, `ssh`, raw sockets) reach nothing under a scope. It works in Seatbelt
and Apple containers; Docker isn't there yet, so a scoped run there says so
(ask for no network, or for all of it). In an Apple container, the proxy's
socket is relayed into the box, where `netfwd` (vm/netfwd, a small static
Linux program) serves it on 127.0.0.1:3128.

**GUI programs.** In an Apple container the model can start a graphical
(X11) program with `start_app`: a browser, an IDE, a disassembler's GUI, a
Windows program under Wine. It runs in the chat's box as a background job, on a
virtual screen (1280×800, in colour) from TigerVNC's Xvnc, which the model
installs first (`install_tools`). If the box has a window manager (openbox,
fluxbox, icewm, xfwm4 or twm), the screen starts it first, so windows get title
bars and can be moved, resized and stacked; without one they stay where they
open. The model is asked to install openbox with TigerVNC. The screen shows on the program's card, scaled to it: click
it to use the program with your mouse and keyboard (⌘ and ⌃ both act as
Control; Tab and the arrows go to the program while it has focus), and the
model can look at it with `screenshot`; each screenshot it takes shows in the
chat too (click it to open it full size). When a program's screen first comes
up, it opens by itself in the larger view, with the chat beside it. **⤢ Larger view** shows the screen over
the window at up to its real size; there, **◧ Chat beside it** keeps the chat
on the left (drag the edge between them), where you can read it and answer
runs, and **⛶ Full screen** takes the window full screen (✕ or Esc goes back).
**⧉ Detach** (on the card, or in the larger view) puts the screen in a window
of its own, for another monitor: it scales to fit, goes full screen on the
monitor it's on, and opens where you left it last time. Closing that window
closes only the view; the program keeps running, its screen back on its card.
The display reaches the app through a
Unix socket the box's helper relays out to a folder only you can open, never
the network. The program stays up between messages (Codex starts a new code
runner for each, which takes over), and ends when it does, when you press
Stop, or when you quit QwO: its VM never runs on after QwO is gone. The screen
updates about 15 times a second, and a view nobody sees (a folded card, a
closed panel, the card's while the larger view is open) asks for none.
- **Allow all** (on a card, or on the Chat tab) lets every run go ahead,
  whatever it asks for. Each still shows on the Runs tab with what it ran with.
- Either way, two kinds of run always ask: one that wants a folder of yours,
  and root in Docker (below).
- **danger mode :P** (on the Chat tab, on a run's card, and on the run in the
  chat) asks you once, then no run of the chat asks at all: not for the
  network, root, powers, one of your folders, or root in Docker. Runs still
  happen in the sandbox with what they ask for, and show on the Runs tab. While
  it's on, the chat's header says **⚠ danger mode :P**; click it to turn it off
  (or use Ask again).
- **Ask again** on the Chat tab goes back to asking for every run.

A request nobody answers is dropped after 15 minutes; stopping the reply
withdraws it. If the app is in the background, its Dock icon bounces.

**Root and powers.** A run is your user with no special powers unless it asks
for more, and says why. It may ask for `root`, or for only the powers a tool
needs while staying your user: `net_raw` (raw sockets: ping, nmap SYN scans,
crafted packets), `net_admin` (the box's own network), `ptrace` (gdb attaching,
strace) and `net_bind_service` (ports below 1024). Root gets root's usual
powers in a container, never all of them. Only in an Apple container or
Docker: Seatbelt runs on your Mac itself, so it refuses both. In an Apple
container each run is a VM of its own, so root there is root of a throwaway VM.
Docker can give powers only to root, so there a power means root with only
that power, and the card warns that root in Docker is a weaker wall: every
container shares Docker's one Linux VM, which Docker Desktop shares your
`/Users` folder with. That is why root in Docker always asks.

**The chat's shell.** For step-by-step work the model uses `run_shell`: each
command starts in the folder the last one ended in, with the variables it
exported (kept in the workspace's `.shell/`), so it can `cd` into a project,
set a target, and run a tool it installed, one approved command at a time.
Its card is titled **Shell** and says where it starts. Each command is still
a run of its own, in its own sandbox, with only what you allow it.

**Long jobs.** For something that runs on (a listener, a scan, a build), the
model uses `start_job`: once you allow it (its card, **Background job**, says
how long it may run), it runs in the background in a sandbox of its own,
starting in the shell's folder, while the model goes on; `job_output` shows
it how it is going, and `stop_job` ends it. On the Runs tab its card shows
its latest output as it comes, with a **Stop** button, and then how it ended.
A job stops when it is done, at its time limit (30 minutes unless the model
asks for more, at most 4 hours), when it has written 50 MB of output, when
you or the model stop it, or when the chat's agent stops. In an Apple
container it gets a copy of the box (an APFS clone, free until written to),
so other runs don't wait for it; what it changes in the system is not kept.
Apple containers and Docker only.

**Installing tools: the chat's box.** When a task needs a tool the image
lacks (nmap, binwalk, gdb, a Python or npm package), the model asks with
`install_tools`: apt (Debian packages), pip or npm, and plain package names
only (no web addresses, paths or options). The card shows each package, where
it comes from (Debian's package servers, PyPI, the npm registry), that the
install runs as root and with the network, for the install only, and the
exact command. Only **Allow once** or **Deny**: an install never goes ahead
without asking, unless Allow all is on (and in Docker, not even then).

What it installs stays in the chat's **box**, so later runs find it; each run
still gets only what you allow it (as you, no network, unless you say
otherwise). Python, bash and sh share one box; JavaScript has its own. In an
Apple container the box is a small disk of the chat's own changes, layered
over the image, which is unpacked once and shared by every chat (nmap and
its libraries come to about 50 MB; what an install downloads and then deletes
is given back to the Mac's disk at once). In Docker it is an image of the chat's
own. The Chat tab says what the box has and what it takes on disk; **Reset
box** deletes it (and the Docker images), and runs start from the plain image
again. A chat that never installed anything has no box: each run starts
fresh from the image, read-only. Seatbelt can't install anything.

When you reset the box, the model is told: with your next message (a note
marked as the app's, not shown in your message), and, if it is in the middle
of a reply, with its next run's result.

**Systems: other Linux distributions.** By default a run uses its language's
image (Debian, with the language ready). A run can name a **system** instead,
and its shell commands, jobs and installs then use that system's image:

| id | System | Image | Installs with |
|---|---|---|---|
| `kali` | Kali Linux | `kalilinux/kali-rolling` | apt (Kali's servers) |
| `ubuntu` | Ubuntu 24.04 | `ubuntu:24.04` | apt |
| `debian` | Debian | `debian:stable-slim` | apt |
| `alpine` | Alpine Linux | `alpine:3` | apk (its shell is sh, not bash) |
| `fedora` | Fedora | `fedora:latest` | dnf |
| `opensuse` | openSUSE Tumbleweed | `opensuse/tumbleweed` | zypper |
| `arch` | Arch Linux (Intel) | `archlinux` | pacman (Intel only: through Rosetta, below) |
| `windows` | Windows programs (Wine) | `archlinux` | pacman (Wine, below) |

They are all official images for Apple silicon and share the one kernel, so
each system costs only its own download, the first time it is used. A system
starts small: the model installs what a task needs (Python too), with the
system's own package manager, or pip and npm once Python or Node is there.
Each system has its own box, so tools installed in Kali are not in Ubuntu.
The model sees the list with `list_systems`; its request's card has a
**System** line saying which one it asked for. **System** on the Chat tab
picks who decides: **The model chooses** (the default), or one system for the
chat, which every run then uses (the card says so, and a run naming another is
refused). The model is told when you change it, with your next message.

Add your own systems in `sandbox_systems.json` in the data folder, in the
same form as the app's (`python/sandbox_systems.json`): `id`, `name`,
`image`, `manager` (apt, apk, dnf, zypper or pacman), `source` (where its
packages come from, shown before an install), `shell` (bash or sh) and
`about`, and `arch` (`x86_64` for an image with only an Intel variant). One
with the id of the app's replaces it. Systems need an Apple container or
Docker: Seatbelt runs on the Mac itself.

**Emulation is opt-in.** **Settings → Sandbox** has three switches, all off
until you turn them on, because each downloads a lot and runs code another way:

| Switch | What it allows | Size |
|---|---|---|
| Intel (x86_64) programs | `arch: "x86_64"` runs, and the Intel-only systems (`arch`, `windows`) | each system's Intel image (a few hundred MB), and an Intel box per chat |
| Other CPUs' programs | installing an emulator in a box (`qemu-user` and other `qemu-*` emulators, `box64`, `box86`, `fex-emu`) | up to about 500 MB in that box |
| Windows programs | installing Wine (`wine*`, `winehq*`) and the `windows` system; needs Intel on | about 900 MB per chat, besides Arch's Intel image |

The switches are described in `python/sandbox_switches.json` (what each allows,
the CPU or packages that need it, which it requires), which both the app and
the code runner read. While one is off, `list_systems` tells the model so, and a run or install that
needs it is refused, saying where you turn it on. The switches gate runs and
installs: a run you allow the network could still download an emulator
itself. The tab also says whether Rosetta for Linux is installed. Chats get
the new choice when they start (or start again). QEMU's disk tools
(`qemu-utils`, `qemu-img`) aren't emulators and need no switch.

**Emulation: programs for other CPUs.** With Intel programs on, a run can ask for `arch: "x86_64"`:
it then runs in the system's **Intel** variant, through Apple's **Rosetta**
inside the VM. That is for an Intel binary (a CTF's, a sample's) or a tool
built only for Intel, and it is slower than this Mac's own. The card says so
on a **CPU** line. The Intel variant has a box of its own, and Arch Linux,
whose official image is Intel only, always runs this way. It needs an Apple
container (not Docker or Seatbelt) and Rosetta installed on this Mac. The app
never installs Rosetta itself: without it, the run is refused, saying that
you can install it with `softwareupdate --install-rosetta` in Terminal.

For other CPUs (ARM 32-bit, MIPS, RISC-V, PowerPC, s390x), with other CPUs on, the model installs
`qemu-user` in the box and runs the program with `qemu-<cpu>`
(`qemu-riscv64 ./prog`, with `-L` and the cross libc for one that isn't
static). That is an ordinary program in the box, with nothing more allowed.

**Windows programs: Wine** (with Windows programs on). The `windows` system is Wine 11 in Arch Linux
(Intel), through Rosetta. The model installs `wine` there once (its card, as
any install's: about 670 MB, a minute), then runs Windows programs with
`wine program.exe` in its shell. Until Wine is installed, a run there is
refused, saying how to install it. Wine's Windows folder (its C: drive and
registry) is kept in the chat's box, so a program's settings and files stay
between runs (about 200 MB more); the workspace is `Z:\workspace`. Runs take a
few seconds each (the first, which sets up Windows, about 8).

What it can't do yet: **32-bit** Windows programs don't run, because Rosetta in
Linux runs only 64-bit Intel code; and programs can't show a window (no
display yet). For those, the next step is a full Windows virtual machine.
Rosetta may print `assertion failed [x86_avx_state_ptr…]` on stderr while
Wine runs: it is harmless.

A system may carry what such a setup needs (in `sandbox_systems.json`, also for
your own): `env` (variables its runs get), `needs` (packages it must have
before a run), `after_install` (run as root after each install in it; `{uid}`
and `{gid}` are yours) and `after_run` (ends each shell command and job).

What a run can do:

- read the system (`/usr`, `/System`, Homebrew, ...) and the interpreter's
  own folder, and read and write the chat's **workspace**
  (`history/<id>/sandbox/` in the data folder, its home folder and temporary
  folder). Files stay there between runs: the model can build on what an
  earlier run wrote, and read it back with the runner's `list_files` and
  `read_file`, which need no approval. **Show workspace** opens it in Finder;
- nothing else of yours: your home folder, `~/.ssh`, `~/.codex`, the
  keychains and your documents can't be read, nor their names listed;
- no network, unless you allowed it for that run: either only the hosts the
  run names (a **network scope**, below), or the internet and your local
  network, including services on this Mac that listen on all its addresses;
- one folder of yours, read and write, if you allowed it for that run (never
  your whole home folder, nor anything above it).

The model is asked to wait for a run's result, but it may end its reply
without (Codex can leave a call running and answer at once). In a Codex chat
the code runner stays up for the whole chat, as the delegate does, so a run you
allow after that still runs, and its output still reaches its card; the
runner's `recent_runs` gives the model the runs it missed. A card whose runner
has gone (a worker that was stopped, say) stops waiting and says why.

It also gets none of the app's environment (no API keys), and limits: a time
limit (60 s unless the model asks for more, at most 10 minutes), 2 GB of
memory for all its processes together, files of at most 200 MB, and 64
processes. When a run ends, everything it started is stopped, even a process
that detached itself. Each result starts with the sandbox it ran in.

## Appearance

**Settings… → Appearance** has six themes (Indigo, Graphite, Forest, Ocean,
Ember, Rose), each in a light and a dark version, and whether to follow
macOS's light or dark setting or always use one. A theme shows as soon as it is
picked; Cancel puts the old one back. The app's `:3` icon in the Dock takes the
theme's colours while it runs.

## Chat

- **Enter** sends, **Shift+Enter** starts a new line.
- The message box writes Markdown as a notes app does: Shift+Enter in a list
  starts the next item (`2.` after `1.`, `-` after `-`, `- [ ]` after a
  checkbox) and ends the list on an empty one, renumbering the items after it;
  **Tab** / **Shift+Tab** indent and outdent list items (elsewhere Tab moves on
  to the next control); ⌘B / ⌘I put `**bold**` / `*italic*` around the
  selection. A list pasted from a web page or another app keeps its numbers
  and bullets.
- While a reply is being written, **Send** becomes **Stop** (or press Esc).
  What was written so far is kept, in the transcript and in what the model sees
  next.
- **Attach…** adds files to the next message: images go to the model as images
  (large ones are scaled down first), text files are inlined, and other files
  are passed as a path that a tool can open.
- Answers are rendered as Markdown. Each code block is a card with its
  language and a **Copy** link; right-click a reply for **Copy Code** or
  **Copy as Markdown**. Copying a selection gives plain text with the line
  breaks kept, and dragging a selection past the top or bottom of the
  transcript scrolls it.
- Each tool call is one line, with the tool and what it was asked (the command,
  the file …; hover for all of it). Its result shows its first few lines, with
  **Show all** for the rest.
- Text fields take the usual macOS keys, including ⌘⌫ / ⌘⌦ (delete to the
  start / end of the line) and ⌥↑ / ⌥↓ (by paragraph), and the **Edit** menu
  has Undo, Cut, Copy, Paste and Select All.
### The chat's panel

On the right of a chat is its panel (**Panel** at the top, **View > Hide
Panel** or ⌃⌘P hides and shows it; the app remembers), with six tabs:

- **Chat**: what the chat runs with. The **model** (any provider's) and the
  **effort** apply from your next message on, in the same conversation; see
  below. **Usage** shows how much of your limits is used: for Claude Code, the
  Claude plan's 5-hour and 7-day windows (as Claude Code reports them after each
  reply, so they appear after the first one); for an API provider such as
  OpenAI, its requests and tokens left this minute (from the headers of its
  last reply); and the tokens this chat has used since it was opened. Tick the
  **MCP servers** it should have, add or remove **workers**
  (and their Sub-agents), then **Apply**: the agent starts again with them and
  carries on with the same conversation. **Undo** forgets the changes.
- **Active**: the reply being written (its prompt, tool calls and time so far),
  and the worker jobs running or waiting, with their times, their progress and
  details, and Stop.
- **History**: the model's work for each prompt (see below).
- **Workers**: each worker, what it is suited to, and all of its jobs, newest
  first; hover over a job for its answer or its error.
- **Runs**: the code the chat ran in the sandbox, newest first (see Running
  code).
- **Log**: what the agent and its MCP servers print: how they started, what
  connected, errors.

### The model's work, apart from its answers

By default the transcript holds your prompts and the model's answers only. What
the model did on the way (its reasoning, each tool call and result, and what it
wrote between them) goes to the panel's **History** tab, one page per prompt:

- Under each prompt that took work, one line says what it took
  ("⚙ 7 tool calls · reasoning · 2 min ›"); click it to open that prompt's page.
- While a reply is being worked on, the panel opens (unless you closed it) and
  shows **Active**; the menu at the top of **History** picks a prompt.
- **View** at the top chooses, for this conversation, between **Work beside the
  answers** and **Work in the transcript** (everything in one column, in the
  order it happened). The choice is kept with the conversation, and switching
  redraws it at once, e.g. to skim an old chat for what was concluded.

Errors and stops stay in the transcript in either view.

### Changing the model

Pick another entry in the model picker: one of your local models, or Claude
Code with its default model, Fable 5.2, Opus 5.5, Sonnet 5.5 or Haiku 5.5. The
model you switch to gets the whole conversation, and each answer in the
transcript is labelled with the model that wrote it.

- From one local model to another, or one Claude model to another, the change
  is immediate.
- Between a local model and Claude Code the other backend is started on the
  saved conversation, which takes a few seconds (it reconnects the MCP
  servers).
- The local models listed are the ones in Settings plus what the running
  server reports. A server that serves one model at a time is restarted for
  the new one if the app started it; see [Providers](#providers).

### Effort

The scale sets how much the model thinks before it answers. **Default** says
nothing and leaves it to the model.

| | Levels | What is done |
|---|---|---|
| Claude Code | Low · Medium · High · Extra high · Max | Claude Code's own effort setting (`--effort`). Changing it restarts Claude Code, which resumes its copy of the conversation. |
| API provider (local model, OpenAI, …) | Off · Low · Medium · High | Off switches a thinking model's reasoning off. The other levels ask for reasoning at that level, and Low and Medium also cap it. |

There is no single way to ask an OpenAI-compatible server for this, so a
request carries the fields the common servers read (`reasoning_effort`,
`chat_template_kwargs.enable_thinking`, `thinking_token_budget`) and each
server uses the ones it knows. How much difference a level makes therefore
depends on the server and the model; a server that refuses the request because
of these fields is asked again without them. The level is saved with the
conversation, and the start page has the same scale for a new one.

The model's reasoning is kept out of the answer and shown as a collapsed
**Thinking…** block (click to open) that turns into "Thought for N s" when the
answer starts. For a local model, reasoning is recognised whether the server
sends it separately (`reasoning_content`), the model wraps it in
`<think>…</think>`, or only a closing `</think>` appears because the model's
chat template opens the tag itself. In that last case the first reply of a
model is corrected once it is recognised, and the app remembers the model
behaves that way (`model_traits.json` in the data folder).

Some servers add tools while running (the Ghidra bridge loads tool groups on
request); the agent re-reads the tool list after every tool call.

## Saved sessions

Every chat and every script run is saved as it happens and listed in the
sidebar, most recently used first. Click one to open it; right-click to rename
or delete it; type in **Filter** (⌘F) to narrow the list. The button next to
the app's name (or **View > Hide Sidebar**, ⌃⌘S) folds the sidebar to a narrow
rail with **New session** and **Settings**; the app remembers which you chose.
The rail also keeps a button for each chat used in the last 24 hours (up to ten,
by the first letters of their titles; hover for the title and when it was last
used, click to open it). **Settings > Appearance > Recent chats** sets the
hours (0 for none).

- **Chats** come back with their whole transcript (thinking, tool calls,
  attachments) and can be continued. A chat that was cut off mid-reply (the
  app quit, the agent was stopped) is marked as interrupted and continues from
  there.
- **Script runs** come back with their output; **Run again** runs the script
  again and replaces the saved output.

One chat is *open* at a time, and it keeps running while you look at other
pages: **← Back** takes you to the start page without stopping it, so you can
start a service, read a server log, or run a script, and then return with
**Continue “…”** (or by clicking the chat in the sidebar). A reply that was
being written when you left carries on in the background.

To **add or remove MCP servers mid-conversation**, go Back, change the
session's servers (and, if you like, the model and the effort), and press
**Continue “…”**. The agent restarts with the new settings and the same
conversation. The model alone can be changed without leaving the chat; see
[Changing the model](#changing-the-model). Either way it works between any
combination: one local model to another, local model to Claude Code, and back.

- A local model is always sent the complete conversation, tool calls included.
- Claude Code resumes its own session when the conversation has only ever been
  with Claude Code. If part of it happened with a local model, a new Claude
  Code session is started and given the conversation so far as text (long tool
  results shortened, earlier images left out).

## Closing the app

Closing the window or quitting (also with Ctrl-C in the terminal the app was
started from) stops everything the app started:

- the chat's agent and the MCP servers it runs, and a script that is running;
- services behind MCP servers that were started with their **Start** button,
  on this Mac or over ssh, and the ssh tunnels to them;
- the model server, if **Start server** started it, with everything it
  started in turn.

What you started yourself is not touched: a model server from a terminal, or a
service that was already running when the app first looked. If the app is
killed outright or crashes, the agent and its MCP servers still end by
themselves, but a model server or a service it started may be left running.

## Scripts

*Prompt via: Python script* runs a script of yours, or has Claude Code write
one from a description (it is saved to the scripts folder, shown, and run when
you press **Run script**). A script talks to the local model and the session's
MCP servers through one class:

```python
from agent import Agent

with Agent() as agent:            # reads $AI_CONSOLE_CONFIG (written by the app)
    print(agent.tools)            # e.g. ['ghidra__list_functions', ...]
    reply = agent.ask("Which functions call strcpy? One line each.")
```

`ask()` runs a complete turn including any tool calls and returns the answer
without the reasoning; streamed text goes to stdout, tool activity to stderr.
Scripts are run with `python/` on `PYTHONPATH` and these environment variables
set: `AI_CONSOLE_CONFIG`, `OPENAI_BASE_URL`, `OPENAI_API_KEY`, `MODEL`.

## Where things are kept

Nothing is written to the project folder or inside the app. The app follows
Apple's layout for Mac apps, which is the same on every macOS version it runs
on; the folders are named after its bundle id, `io.github.gavcs.ai-console`:

- `~/Library/Application Support/io.github.gavcs.ai-console/`: everything the
  app keeps for you (**Settings… → Open data folder**), listed below.
- `~/Library/Caches/io.github.gavcs.ai-console/`: small images it can draw
  again; safe to delete.
- `~/Library/Preferences/io.github.gavcs.ai-console.plist`: the choices on
  the start page (last model, effort, the session's servers) and the window's size.
- `~/Documents/AI Console/scripts/`: scripts you have Claude write (change it
  in **Settings → Programs and folders**). macOS asks once whether the app may
  use your Documents folder.

Earlier builds kept their data in
`~/Library/Application Support/AI Console/AI Console/`; it is moved to the new
folder the first time the app starts (nothing already there is overwritten).

| | |
|---|---|
| `settings.json` | The providers (with their API keys) and the rest of the Settings dialog. Readable by you only. |
| `mcp_servers.json` | Your MCP servers. |
| `history/<id>/` | One folder per saved session: `meta.json` (kind, title, dates, the model, effort and servers it last ran with), and for a chat `messages.json` (the conversation, in OpenAI chat format plus a few `_`-prefixed keys of the app's own that are never sent to a model; attached images are stored inside it) and `claude.json` (which Claude Code session holds it), or for a script run `output.log`. A chat that runs code also has `sandbox/` (its workspace), `approvals/` (runs waiting for your answer), `sandbox_jobs/` (background jobs' output and state), `box/` (what was installed: `installed.json` and the box's disk) and `sandbox_allow.json` (you chose Always for this chat, with what it granted, or Allow all). Deleting a folder deletes the session. |
| `model_traits.json` | What the app has learned about how a model marks its reasoning. |
| `vm/` | Apple containers: their kernel, and `store/` (the images they have fetched, and the init image unpacked). Delete it to free the space; Set up fetches the kernel again. |
| `runtime/` | The Python the app downloaded on first run (with the MCP client). Delete it and the setup window can fetch it again. |
| `updates/` | Updating QwO: when it last asked GitHub, a download in progress, `update.log` (what the updater did) and the updater itself. Safe to delete while no update is under way. |
| `session.json`, `script_session.json`, `delegate.json`, `claude_mcp.json`, `claude_workspace/` | Working files for the session in progress (`delegate.json` holds the workers' addresses and keys). |



## Safety

- The app runs what you configure: the model server's start command, MCP
  server commands, and ssh to the hosts you name. Read a preset or a pasted
  snippet before saving it.
- A model may call any tool of the MCP servers in the session, without
  asking each time. Tick only what you would let it use.
- The code runner asks before each run, unless you chose Always for the
  chat. Its sandbox keeps a run away from your files and the network. Seatbelt
  is not a virtual machine: a run shares this Mac's kernel; Docker runs it in
  one Linux VM shared by its containers; an Apple container is a VM of its own
  for each run. What you allow on a card (the network, a folder) it really gets.
- An API key entered in Settings is stored as plain text in `settings.json`.
- Conversations, including attached images and tool results, are stored
  unencrypted in the data folder.

## Building a release

```zsh
make dmg        # dist/QwO-<version>-universal.dmg  +  dist/python-runtime-<python>-universal.tar.xz
make app        # just dist/QwO.app
```

[packaging/make_app.sh](packaging/make_app.sh) builds the app against the
official Qt 6.8 (fetched once into `~/Qt` by
[packaging/get_qt.sh](packaging/get_qt.sh), about 1 GB): the last Qt for
macOS 12, built for both Apple Silicon and Intel. It:

- builds a standalone Python (from [uv](https://docs.astral.sh/uv/):
  `brew install uv`) with `requirements.txt` installed, the same package
  versions for both kinds of Mac, merged into one universal Python, and packs
  it as `python-runtime-….tar.xz`. Its address, SHA-256 and size are compiled
  into the app, which downloads it on first run and installs it only if the
  checksum matches;
- puts Qt (only the plugins the app uses), `python/` and `presets/` inside the
  app, and draws the `:3` icon with the app's own logo code
  ([packaging/make_icon.cpp](packaging/make_icon.cpp));
- checks that nothing links outside the app or the Python, that every part has
  code for both architectures and runs on the oldest macOS, then signs both
  and makes the disk image.

The Apple containers helper ([vm/](vm/), Swift; `make vm` builds it alone) goes
into the app when the build has arm64 and the macOS 26 SDK (the Command Line
Tools are enough), signed with the virtualization entitlement it needs; the
checks above leave it out, as it runs only on Apple silicon with macOS 26 or
later, and the app uses it only there. `BUILD_VM_HELPER=0` leaves it out.

**The kernel** Apple containers boot is published once, apart from the app
versions: `bash packaging/make_kernel.sh` takes it out of Kata Containers'
release (python/vm_kernel.json says which, and its checksum) into `dist/`,
with a note on its GPL source; upload both to the release
`kernel-6.18.56-208`. Until it is there, Set up offers Kata's whole archive
instead (645 MB, of which only the kernel is kept).

**Publishing:** upload both files to the GitHub release `v<version>` (the
version in `include/Settings.h`); the app fetches the Python from
`https://github.com/gavcs/QwO/releases/download/v<version>/`. Upload
the archive from the same build as the DMG: the checksum compiled into the app
is that archive's.

Options are environment variables: `BUNDLE_PYTHON=1` (put the Python inside
the app instead: a ~200 MB app that needs no download), `RUNTIME_BASE_URL`
(where the archive is published), `QT_PREFIX` (another Qt; Homebrew's works,
but only for your own macOS version or newer), `ARCHS`, and for signing
`CODESIGN_IDENTITY` (a Developer ID; without one the app is signed ad hoc)
and `NOTARY_PROFILE` (a `notarytool` keychain profile, to notarize and staple
the DMG so it opens without a warning).

### Releasing with GitHub Actions

Releases are built on GitHub ([.github/workflows/release.yml](.github/workflows/release.yml)),
and nothing is public until you have written what's new:

1. Set the version in `include/Settings.h` (`AI_CONSOLE_VERSION`), commit and
   push.
2. Tag it and push the tag:

   ```zsh
   git tag v0.2.0
   ```
   ```zsh
   git push origin v0.2.0
   ```

3. The workflow runs the tests, builds the universal app on a macOS 26 runner
   (so the Apple containers helper is in it), and makes a **draft** release
   "QwO 0.2.0" with the DMG, the Python runtime (the app downloads it from this
   release, checked against the SHA-256 compiled in) and their checksums. Its
   description is a placeholder, with the install steps, the commits since the
   last release and the checksums under it.
4. On GitHub (**Releases**), edit the draft: write what's new in place of the
   placeholder, then **Publish**. A release published with the placeholder
   still there, or with nothing written, is put back to draft
   ([release-check.yml](.github/workflows/release-check.yml)).

A tag that doesn't match the version stops the build, and a published release
isn't built again; running it again for a draft replaces the draft's files and
keeps its description. **Actions → release → Run workflow** builds an existing
tag by hand (and can skip the tests). Without signing secrets the app is
signed ad hoc, as a local build is; with `MACOS_CERTIFICATE`,
`MACOS_CERTIFICATE_PASSWORD` and `CODESIGN_IDENTITY` it is signed with your
Developer ID, and with `NOTARY_KEY`, `NOTARY_KEY_ID` and `NOTARY_ISSUER` (an
App Store Connect API key) the DMG is notarized too.

The kernel is published once, apart from the versions: **Actions → kernel →
Run workflow** takes it out of Kata's release and publishes it, with its source
note, to the release `python/vm_kernel.json` names.

## Tests

```zsh
make test
```

Builds headless drivers from the app's own objects and runs them against a
fake model server and a fake `claude` CLI, plus the workers' delegate server,
the code runner's sandbox and approvals, and the first-run Python download
against local stand-ins, so no model, login
or network is needed and none of your settings are touched. See [tests/README.md](tests/README.md).

## Troubleshooting

- **"can't import the mcp package"** on the start page: install the
  requirements with the Python the app uses
  (`python3 -m pip install -r requirements.txt`), or choose the right
  interpreter in Settings.
- **"Start server" fails at once / asks for a password.** The server is run as
  you, never with `sudo`. If it only works with `sudo` in a terminal, its files
  or its model cache were probably created by root; give them back to your user
  (for example `sudo chown -R "$USER":staff ~/.cache ~/.local`).
- **A program is not found although it works in your terminal.** Started from
  Finder, an app does not get your shell's `PATH`. The app adds `~/.local/bin`,
  `/usr/local/bin` and `/opt/homebrew/bin`; for anything elsewhere, give the
  full path in Settings (or start the app from a terminal with `make run`).
- **The model never uses tools.** The model or the server's settings don't
  support tool calls; see [Providers](#providers).
- **Claude Code: "Not logged in".** Run `claude` in a terminal and `/login`.

## Plugins

**Settings → Plugins** lists the plugins there are: those you installed and
those you are developing (none comes with the app). Each can be
turned on and off; the list says what each adds, what it asks for and where
its code is.

- **Browse plugins…** lists what QwO's plugin index (and any others you add
  with **Indexes…**) has, with Install and Update: the download's SHA-256 is
  checked against the index before its install page. Once a day it can check
  for newer versions of the plugins you installed (a box to untick); a newer
  one is said in the list (⬆) and in the status bar. Nothing installs by
  itself. To list a plugin, see [index/README.md](index/README.md).
- **Install from archive…** takes a plugin's release archive (`.zip`,
  `.tar.gz` or `.tar.xz`). Before anything is installed, its page shows what it
  adds, what it asks for, its warnings, whether it has a program of its own,
  and the archive's SHA-256. It installs turned off. Every file is pinned: if
  one changes, the plugin is turned off until you install it again.
- **Installing a newer version** says what it asks for that's new, and keeps
  the version it replaces: **Go back a version** puts that back.
- **Install for development…** uses a plugin from its folder, unpinned, so
  your changes show at once. Installing it allows what it asks for; if its
  `plugin.json` later asks for more, it is turned off, the list names what it
  asks for, and **Allow what it asks for…** shows its install page again.
  Browse plugins offers **Switch to** the index's version of a plugin you have
  a development copy of: your folder is left alone.
- **Remove** deletes its files; its storage (`plugin-data/<id>/` in the data
  folder) is kept unless you untick that.

What a plugin can add:

| Kind | What it is | Where it shows |
|---|---|---|
| MCP server presets | Servers to add, with the plugin's files | The Add dialog, marked with the plugin's name |
| Sandbox systems and switches | Linux systems for the code runner, opt-in switches | The chat's System picker, Settings → Sandbox |
| Commands | `/name …`: a message template, or something its program answers | Type `/` in the message box (a hint lists them), or the **/** button |
| File actions | Offered for files they match (by extension or first bytes) | ◆ on an attached file's chip |
| Chat presets | Servers, Run code, a sandbox system, instructions for the model, a first message | **Start from** on the start page |
| Panels | Views its program fills and updates, drawn with the app's own widgets | A chat's **Plugins** tab |
| Cards | How a tool's results are shown (a code card, Markdown) | In the chat, for that tool |
| Settings | A form of its own | Under the plugin in Settings → Plugins |
| Sandboxes | Another place for the code runner's runs (a VM, another machine) | Settings → Sandbox, once it passes the checks |

**A plugin's program.** Plugins written for plugin API 0.2 can have a program:
it runs as you, separate from the app, started when the app starts (or the
plugin is turned on) and stopped when it quits (or the plugin is turned off).
It talks to the app over its stdin and stdout, and the app checks every
request it makes against what you allowed it: reading chats, writing in the
input box or leaving the model a note, sending messages, a chat's workspace,
attached files, and links to outside applications (checking that Ghidra is
up, starting it once you say yes). Everything a plugin adds or does to a chat
is marked ◆ with its name; a message it sends starts "[From the … plugin]", so
the model and the saved chat show whose it is. A server made from a plugin's
preset is left out of a session while that plugin is off or its files changed. If its program crashes it is started again, and
after 5 crashes in 10 minutes it is left stopped; **Show log** opens what it
printed. The app gives Python programs a library, `aiconsole_plugin`
([sdk/python](sdk/python/README.md)), with a test harness.

[docs/plugins.md](docs/plugins.md) explains the ideas and the trust model;
[docs/plugin-protocol.md](docs/plugin-protocol.md) is the exact contract: the
manifest's kinds, the messages, the widgets, the events and the sandbox
probes.

## How it fits together

| Piece | Role |
|---|---|
| `src/`, `include/` (Qt, C++) | The console: start page, MCP server editor, settings, process logs, chat UI, saved sessions. Starts things and shows output; contains no model or tool logic. |
| `packaging/` | The release build: `make_app.sh` (the self-contained app and the DMG), `get_qt.sh`, `make_icon.cpp`, the app's `Info.plist`. |
| `python/agent.py` | The agent runtime for a local model. Connects to the MCP servers and runs the model↔tool loop against an OpenAI-compatible API. Used by the chat page (JSON lines over stdin/stdout) and by scripts (`from agent import Agent`). |
| `python/claude_agent.py` | The same chat protocol, answered by Claude Code: runs one `claude -p` process that connects to the session's MCP servers itself. |
| `python/history.py` | The saved form of a conversation, shared by both backends. |
| `python/gen_script.py` | "Write a script with Claude": runs `claude -p` with the agent contract as system prompt and saves the result. |
| `python/service_watch.sh` | What a server's **Start** button runs when the server needs a background service: checks whether it is listening, starts it if not, prints what it reports about itself, copies new lines from its log, and keeps watching. Runs directly for a local service, or on the remote host through ssh. When the app closes it is told to stop the service it started. |
| `python/mcp_files.py` | The read-only files MCP server behind the `files` preset. |
| `vm/` (Swift) | `aiconsole-vm`: one program in a lightweight Linux VM of its own (Apple's Containerization), for the code runner; it also fetches the kernel. |
| `python/sandbox.py`, `python/mcp_sandbox.py` | The code runner: one run in an Apple container, Docker or Seatbelt (the profile, limits, clean-up), and the MCP server that asks you (through files in the chat's `approvals/` folder) before each run. Each sandbox is a `Backend` in `sandbox.py`, and what a run may ask for goes by what its backend can do. |
| `python/sandbox_systems.json`, `python/sandbox_switches.json` | The code runner's Linux systems and its opt-in switches (Settings → Sandbox), read by both the app and `sandbox.py`. |
| `python/ghidra_bridge.py` | Runs the Reverse engineering plugin's `ghidra_bridge.py` (which starts the GhidraMCP bridge pointed at one specific Ghidra), for Ghidra servers set up before it moved into the plugin. |
| `presets/*.json` | Ready-made server entries offered in the Add dialog. |
| `include/Settings.h` | The settings and the provider presets. |
| `include/Plugins.h`, `src/PluginsPanel.cpp` | Plugins: reading manifests, installing, pinning, updating and removing them, and Settings → Plugins. |
| `include/PluginIndex.h`, `src/PluginIndex.cpp`, `src/PluginBrowser.cpp`, `index/plugins.json` | Plugin indexes: reading them, downloading with the SHA-256 checked, Browse plugins…, the daily check for updates; QwO's own index. |
| `include/PluginHost.h`, `src/PluginHost.cpp` | Plugins' programs: starting and stopping them, the protocol (docs/plugin-protocol.md), and checking every request against what the plugin was allowed. |
| `src/ChatPagePlugins.cpp`, `src/PanelView.cpp` | What plugins add to a chat: the Plugins tab and its panels, commands, file actions, cards, events. |
| `sdk/python/` | `aiconsole_plugin`, the library plugins' Python programs import, with a harness and `python3 -m aiconsole_plugin check`; `sdk/examples/` has a small plugin and a reference sandbox. |
| `python/plugin_job.py`, `python/backend_check.py` | A background job in a plugin's sandbox; the probes Settings → Sandbox runs before offering one. |
| `include/Contributions.h` | The one place the app takes MCP server presets, sandbox systems and sandbox switches from (and, later, plugins' contributions: [docs/plugins.md](docs/plugins.md)). |
| `include/Commands.h` | How things are run: the environment child processes get, and every command line. |
| `include/LaunchConfig.h` | What a session is started with, the Claude models offered by name, and the effort levels each backend has. |
| `include/ProcessUtil.h` | How a child process is stopped together with everything it started. |
| `include/History.h` | Where saved sessions live on disk and what is in them. |
| `include/Style.h` | The app's look: one palette and one stylesheet, light and dark, following the system setting. |

The model server and the MCP server processes the agent talks to run on this
Mac; what can be local or remote is the *service behind* an MCP server (and a
model server you start yourself can be anywhere).

## Licence

[MIT](LICENSE).
