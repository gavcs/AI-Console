#!/usr/bin/env python3
"""Delegate MCP server (stdio): lets the session's main model hand tasks to "workers".

A worker is another model, possibly from another provider (OpenAI, a local
server, any OpenAI-compatible API). Each task runs as its own agent
conversation through agent.py (Config + AsyncAgent + ToolRegistry), so a
worker can use MCP tools just like the main session.

A worker of kind "claude-code" is Claude Code instead, on the user's own
login: each task is one `claude -p` run, with the same MCP servers (never this
delegate server, so a worker cannot hand tasks on) and none of Claude Code's
own tools. A worker of kind "codex" is OpenAI Codex on the user's ChatGPT
login, the same way: one `codex exec` run per task (see codex_agent.py).

    python3 mcp_delegate.py --config delegate.json

Config file (JSON), written by the app:
  {
    "workers": [
      {"name": "gpt-5-mini", "label": "OpenAI · gpt-5-mini",
       "base_url": "https://api.openai.com/v1", "api_key": "sk-...",
       "model": "gpt-5-mini", "effort": ""},
      {"name": "claude-sonnet-5-5", "label": "Claude Code · Sonnet 5.5", "kind": "claude-code",
       "claude": "/path/to/claude", "model": "claude-sonnet-5-5", "subagents": false,
       "hint": "strong and quick: most coding, analysis and writing"},
      {"name": "Qwen3.5-9B", ..., "max_parallel": 1}     (a local server: one job at a time)
    ],
    "mcp_servers": [ ...same entries as "mcp_servers" in agent.py's session config... ],
    "max_jobs": 4,                       (optional: how many jobs may run at once)
    "status_file": "/path/jobs.json",    (optional: kept up to date with the workers and their jobs,
                                          for the app to show; written whole, then renamed into place.
                                          Next to it: jobs/<id>.json, each job in full with its
                                          progress, and control.json, where the app asks for a
                                          job to be stopped: {"cancel": [ids]})
    "system": "optional extra system prompt for workers"
  }
`name` is unique; `api_key` may be empty. API keys are never printed, logged or
returned: any text that leaves this process has them blanked out.

Tools:
  list_workers()                                  who can take a task, and what each is suited to
  delegate(task, worker, context="", effort="")   start a job (or queue it); returns its id at once
  job_result(job, wait_seconds=30)                wait up to 0..120 s, then report its status
  next_result(wait_seconds=60)                    wait for whichever job finishes next
  cancel_job(job)                                 stop a running or queued job

At most `max_jobs` jobs run at once; more are queued (up to MAX_QUEUED) and
start as others finish.

A worker may have a "hint" (what it is suited to, written by the app), shown
by list_workers so the main model can give each worker work that fits it. A
Claude Code worker with "subagents": true may use Claude Code's own sub-agents
(its Task tool; Claude Code does not let those start more).

Why jobs instead of one blocking call: an MCP client may drop or fail a call
that runs for minutes (Claude Code in headless mode does), so every call here
returns quickly and the main model polls job_result.

The workers run on an event loop of their own, in a background thread, so a
long job never holds up this server's replies. The tools of `mcp_servers` are
opened once, when the first job starts, and shared by every job.

stdout is the MCP protocol; log lines go to stderr. With --http PORT it
serves MCP over HTTP on 127.0.0.1 instead (at --path), so that it can outlive
one client: a Codex chat starts `codex exec` once per message, and the jobs
must not end with the message that started them.
"""
from __future__ import annotations

import argparse
import asyncio
import contextlib
import json
import os
import re
import sys
import tempfile
import threading
import time
from dataclasses import dataclass, field
from typing import Any

import httpx

from mcp.server.fastmcp import FastMCP

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from agent import AsyncAgent, Config, MCPServerConfig, ToolRegistry, open_servers  # noqa: E402

MAX_RESULT_CHARS = 20000     # cap on a worker's answer as returned to the main model
MAX_WAIT_SECONDS = 120
MAX_ERROR_CHARS = 400
MAX_QUEUED = 20              # jobs waiting for a free slot

# How to share out work, said to the main model with the list of workers.
MATCHING = ("Match each task to a worker: hard, long or subtle work (design, tricky reasoning, large "
            "changes) to the most capable worker; small, well-defined, low-stakes work (summaries, "
            "formatting, boilerplate code, simple checks) to the smaller or local ones, which are cheaper "
            "and leave the strong ones free. Check a small model's answer before relying on it.\n"
            "Choose how hard each task is thought about too, with delegate's effort: \"off\" for lookups, "
            "conversions, short rewrites and formatting (a reasoning model then answers at once instead of "
            "reasoning at length first), \"high\" or \"max\" for tricky reasoning or design, and leave it "
            "out for the worker's usual level.")

# What delegate's `effort` may be. A model server takes off/low/medium/high (agent.py's
# effort_fields; "max" there is "high"); Claude Code takes low..max and cannot switch its
# thinking off, so "off" is its lowest level for it.
EFFORTS = ("off", "low", "medium", "high", "max")
CLAUDE_EFFORT = {"off": "low", "low": "low", "medium": "medium", "high": "high", "max": "max"}

WORKER_SYSTEM = (
    "You are a worker model. Another AI model (the coordinator) has handed you one task to do. "
    "Do it yourself, using the tools available to you when they help. You cannot ask questions "
    "back: if something is unclear, make a reasonable assumption and say so briefly. "
    "Answer with the result only - no greeting, no restating the task - because your whole reply "
    "is passed back to the coordinator as the result of this task."
)

mcp = FastMCP("delegate", log_level="WARNING")   # no per-request INFO lines on stderr


def _log(msg: str) -> None:
    print(f"[delegate] {msg}", file=sys.stderr, flush=True)


# --------------------------------------------------------------------------- config

@dataclass
class Worker:
    name: str
    label: str
    base_url: str
    model: str
    api_key: str = ""
    effort: str = ""
    kind: str = "api"                   # "api" (OpenAI-compatible), "claude-code" or "codex"
    claude: str = ""                    # kind "claude-code": the claude command
    codex: str = ""                     # kind "codex": the codex command
    subagents: bool = False             # kind "claude-code": may use Claude Code's own sub-agents
    hint: str = ""                      # what it is suited to (for the main model)
    max_parallel: int = 0               # its own limit on jobs at once (0: none); 1 for a local server,
                                        # which answers one request at a time (vllm-mlx answers the
                                        # others at once, with nothing)


def worker_servers(servers: list[dict[str, Any]], who: str) -> list[dict[str, Any]]:
    """The session's MCP servers as a worker gets them: the code runner says which worker
    asks to run something, so that its approval request in the chat names it."""
    out = []
    for s in servers:
        if s.get("name") == "sandbox" and str(s.get("command", "")) and "--who" not in (s.get("args") or []):
            s = dict(s, args=list(s.get("args") or []) + ["--who", who])
        out.append(s)
    return out


@dataclass
class Settings:
    workers: dict[str, Worker] = field(default_factory=dict)
    mcp_servers: list[MCPServerConfig] = field(default_factory=list)
    raw_mcp_servers: list[dict[str, Any]] = field(default_factory=list)   # as in the file, for Claude Code
    max_jobs: int = 4
    system: str = ""
    status_file: str = ""
    secrets: list[str] = field(default_factory=list)   # every api_key, to blank out of any output

    @classmethod
    def load(cls, path: str) -> "Settings":
        with open(path, encoding="utf-8") as f:
            raw = json.load(f)
        s = cls(mcp_servers=[MCPServerConfig.from_json(m)
                             for m in worker_servers(raw.get("mcp_servers", []), "a worker")],
                raw_mcp_servers=list(raw.get("mcp_servers", [])),
                max_jobs=max(1, int(raw.get("max_jobs", 4) or 4)),
                status_file=str(raw.get("status_file", "") or ""),
                system=str(raw.get("system", "") or ""))
        for w in raw.get("workers", []):
            name = str(w.get("name", "")).strip()
            if not name or not w.get("model"):
                _log("skipping a worker with no name or model")
                continue
            if name in s.workers:
                _log(f"skipping a second worker named {name!r}")
                continue
            key = str(w.get("api_key", "") or "")
            s.workers[name] = Worker(name=name, label=str(w.get("label", "") or name),
                                     base_url=str(w.get("base_url", "") or Config.base_url).rstrip("/"),
                                     model=str(w["model"]), api_key=key, effort=str(w.get("effort", "") or ""),
                                     kind=str(w.get("kind", "") or "api"), claude=str(w.get("claude", "") or ""),
                                     codex=str(w.get("codex", "") or ""),
                                     subagents=bool(w.get("subagents", False)), hint=str(w.get("hint", "") or ""),
                                     max_parallel=max(0, int(w.get("max_parallel", 0) or 0)))
            if key:
                s.secrets.append(key)
        # Credentials in the tool servers' settings are kept out of output too:
        # every header value ("Bearer abc" -> "abc" as well) and secret-looking env vars.
        for m in s.mcp_servers:
            values = list(m.headers.values())
            values += [v for k, v in m.env.items() if re.search(r"(?i)key|token|secret|passw|auth", k)]
            for v in map(str, values):
                s.secrets += [part for part in [v, *v.split()] if len(part) >= 8]
        s.secrets = sorted(set(s.secrets), key=len, reverse=True)   # longest first
        return s


SETTINGS = Settings()


def scrub(text: str) -> str:
    """Blank out every known secret."""
    for secret in SETTINGS.secrets:
        if secret:
            text = text.replace(secret, "***")
    return text


def _duration(secs: float) -> str:
    secs = int(secs)
    return f"{secs} s" if secs < 120 else f"{secs // 60} min {secs % 60} s"


def _short(text: str, limit: int = MAX_ERROR_CHARS) -> str:
    text = " ".join(text.split())
    return text if len(text) <= limit else text[:limit] + "..."


# --------------------------------------------------------------------------- jobs

@dataclass
class Job:
    id: int
    worker: Worker
    task: str
    context: str
    started: float = field(default_factory=time.monotonic)   # queued, then (re)set when it starts
    finished: float | None = None
    state: str = "queued"               # queued | running | done | failed | cancelled
    reported: bool = False              # its outcome was given out (job_result or next_result)
    waits: bool = False                 # it was queued when it was handed out
    effort: str = ""                    # how hard it is thought about ("" = the worker's usual)
    queued_for: float = 0.0             # seconds it waited before it started
    created_at: float = field(default_factory=time.time)    # wall-clock times, for the status file
    started_at: float = 0.0
    finished_at: float = 0.0
    answer: str = ""
    error: str = ""
    tool_calls: int = 0
    last_tool: str = ""
    future: Any = None                  # concurrent.futures.Future of the run, on the pool's loop
    progress: list[dict[str, Any]] = field(default_factory=list)   # what it did so far, for the app
    writing: str = ""                   # text it is writing now (an API worker streams it)
    stopped_by_user: bool = False
    _written: float = 0.0               # when its details file was last written

    def note(self, kind: str, text: str) -> None:
        """One step of its progress: "tool" (a call), "result" (its answer), "text", "thinking"."""
        text = scrub(str(text)).strip()
        if not text:
            return
        self.progress.append({"t": time.time(), "kind": kind, "text": text[:PROGRESS_CHARS]})
        del self.progress[:-MAX_PROGRESS]
        write_details(self)

    def elapsed(self) -> str:
        return _duration((self.finished or time.monotonic()) - self.started)

    def waited(self) -> str:
        """", after N s in the queue" when it waited for its turn; the times say how long it ran."""
        return f", after {_duration(self.queued_for)} in the queue" if self.queued_for >= 1 else ""

    def status(self, offset: int = 0) -> str:
        head = f"job {self.id} ({self.worker.name}" + (f", effort {self.effort})" if self.effort else ")")
        if self.state == "queued":
            return (f"{head}: queued for {self.elapsed()}, waiting for a free slot (at most "
                    f"{SETTINGS.max_jobs} jobs run at once). Ask again with job_result or next_result.")
        if self.state == "running":
            tools = f"; {self.tool_calls} tool call(s) so far" if self.tool_calls else ""
            last = f" (last: {self.last_tool})" if self.last_tool else ""
            return f"{head}: running for {self.elapsed()}{tools}{last}. Ask again with job_result to wait more."
        if self.state == "done":
            answer = self.answer.strip()
            if offset:
                part = answer[offset:offset + MAX_RESULT_CHARS]
                more = len(answer) - offset - len(part)
                tail = (f"\n...[{more} more chars: job_result(\"{self.id}\", offset={offset + len(part)})]"
                        if more > 0 else "\n[end of the answer]")
                return f"{head}: done; the answer from character {offset} of {len(answer)}:\n\n{part}{tail}"
            if len(answer) > MAX_RESULT_CHARS:
                more = len(answer) - MAX_RESULT_CHARS
                answer = (answer[:MAX_RESULT_CHARS] + f"\n...[{more} more chars: get them with "
                          f"job_result(\"{self.id}\", offset={MAX_RESULT_CHARS})]")
            return f"{head}: done in {self.elapsed()}{self.waited()}.\n\n{answer}"
        if self.state == "failed":
            return f"{head}: failed after {self.elapsed()}{self.waited()}: {self.error}"
        if self.stopped_by_user:
            return f"{head}: stopped by the user after {self.elapsed()} (they chose Stop in the app)."
        return f"{head}: cancelled after {self.elapsed()}."


class Pool:
    """Runs jobs on an event loop of its own, in a background thread.

    The tool servers are opened by one long-lived task on that loop (MCP client
    connections must be opened and closed by the same task), the first time a
    job needs them, and are shared by every job after that.
    """

    def __init__(self) -> None:
        self.jobs: dict[int, Job] = {}
        self.next_id = 1
        self.lock = threading.Lock()
        self.loop = asyncio.new_event_loop()
        self._registry: ToolRegistry | None = None
        self._servers_ready: asyncio.Event | None = None
        self._servers_task: asyncio.Task[None] | None = None
        self._shutdown: asyncio.Event | None = None
        self._slots: asyncio.Semaphore | None = None   # at most max_jobs jobs run at once
        self._worker_slots: dict[str, asyncio.Semaphore] = {}   # a worker's own max_parallel
        threading.Thread(target=self._run, name="delegate-workers", daemon=True).start()

    def _run(self) -> None:
        asyncio.set_event_loop(self.loop)
        self.loop.run_forever()

    # ---- tool servers, shared by all jobs
    async def _hold_servers(self) -> None:
        assert self._servers_ready is not None and self._shutdown is not None
        try:
            async with open_servers(SETTINGS.mcp_servers, lambda m: _log(scrub(m))) as registry:
                self._registry = registry
                self._servers_ready.set()
                await self._shutdown.wait()
        except BaseException as e:  # noqa: BLE001 - jobs then run without tools
            _log(scrub(f"tool servers closed: {type(e).__name__}: {e}"))
            self._registry = self._registry or ToolRegistry()
            self._servers_ready.set()
            if isinstance(e, asyncio.CancelledError):
                raise

    async def _tools(self) -> ToolRegistry:
        if self._servers_task is None:
            self._servers_ready, self._shutdown = asyncio.Event(), asyncio.Event()
            if SETTINGS.mcp_servers:
                self._servers_task = self.loop.create_task(self._hold_servers())
            else:
                self._registry = ToolRegistry()
                self._servers_task = self.loop.create_task(self._shutdown.wait())
                self._servers_ready.set()
        assert self._servers_ready is not None
        await self._servers_ready.wait()
        assert self._registry is not None
        return self._registry

    # ---- one job
    async def _run_claude(self, job: Job) -> str:
        """Run one task as `claude -p`; returns its answer, or raises with Claude Code's reason."""
        from claude_agent import mcp_config      # how Claude Code is given the session's MCP servers

        w = job.worker
        if not w.claude:
            raise RuntimeError("the claude command was not found; install Claude Code or set it in Settings")
        conf, allowed = mcp_config(worker_servers(SETTINGS.raw_mcp_servers, w.label or w.name))
        system = WORKER_SYSTEM + f"\n\nYou are the model {w.model}." \
            + (f"\n\n{SETTINGS.system}" if SETTINGS.system.strip() else "")
        message = f"Context:\n{job.context.strip()}\n\nTask:\n{job.task.strip()}" if job.context.strip() \
            else job.task.strip()
        # A folder of its own, so Claude Code picks up no CLAUDE.md or project settings by accident.
        with tempfile.TemporaryDirectory(prefix="ai-console-worker-") as workdir:
            mcp_path = os.path.join(workdir, "mcp.json")
            with open(mcp_path, "w", encoding="utf-8") as f:
                json.dump(conf, f)
            cmd = [w.claude, "-p", "--output-format", "stream-json", "--verbose",   # its steps as they happen
                   "--mcp-config", mcp_path, "--strict-mcp-config",
                   # none of Claude Code's own tools, or only its sub-agents (Task)
                   "--tools", "Task" if w.subagents else "",
                   "--permission-mode", "dontAsk",        # refuse, never prompt
                   "--no-session-persistence",
                   "--append-system-prompt", system]
            if w.subagents:
                allowed = [*allowed, "Task"]
            if allowed:
                cmd += ["--allowedTools", ",".join(allowed)]
            if w.model:
                cmd += ["--model", w.model]
            effort = CLAUDE_EFFORT.get(job.effort, "") or w.effort
            if effort:
                cmd += ["--effort", effort]
            # This server usually runs under Claude Code (the main model), which
            # marks its children so that a nested Claude Code refuses to start.
            env = {k: v for k, v in os.environ.items() if k not in ("CLAUDECODE", "CLAUDE_CODE_ENTRYPOINT")}
            proc = await asyncio.create_subprocess_exec(
                *cmd, cwd=workdir, env=env, stdin=asyncio.subprocess.PIPE,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, limit=64 * 1024 * 1024)
            assert proc.stdin and proc.stdout and proc.stderr
            proc.stdin.write(message.encode("utf-8"))
            await proc.stdin.drain()
            proc.stdin.close()
            err_task = asyncio.create_task(proc.stderr.read())
            data: Any = {}
            try:
                async for raw in proc.stdout:
                    try:
                        ev = json.loads(raw)
                    except ValueError:
                        continue
                    if not isinstance(ev, dict):
                        continue
                    kind = ev.get("type")
                    blocks = (ev.get("message") or {}).get("content") if kind in ("assistant", "user") else None
                    for b in blocks if isinstance(blocks, list) else []:
                        if not isinstance(b, dict):
                            continue
                        if b.get("type") == "text":
                            job.note("text", b.get("text", ""))
                        elif b.get("type") == "thinking":
                            job.note("thinking", b.get("thinking", ""))
                        elif b.get("type") == "tool_use":
                            job.tool_calls += 1
                            job.last_tool = str(b.get("name", ""))
                            job.note("tool", f"{job.last_tool}  {_args_text(b.get('input'))}")
                            write_status()
                        elif b.get("type") == "tool_result":
                            c = b.get("content")
                            shown = "\n".join(str(x.get("text", "")) for x in c if isinstance(x, dict)) \
                                if isinstance(c, list) else str(c or "")
                            job.note("result", shown)
                    if kind == "result":
                        data = ev
                await proc.wait()
            except asyncio.CancelledError:
                with contextlib.suppress(ProcessLookupError):
                    proc.kill()
                await proc.wait()
                raise
            err = await err_task
        if not isinstance(data, dict) or "result" not in data:
            why = err.decode("utf-8", "replace").strip().splitlines()[-1:] or [f"exit code {proc.returncode}"]
            raise RuntimeError(f"Claude Code: {why[0]}")
        if data.get("is_error"):
            raise RuntimeError(f"Claude Code: {data.get('result') or data.get('subtype') or 'error'}")
        return str(data.get("result") or "")

    async def _run_codex(self, job: Job) -> str:
        """Run one task as `codex exec`; returns its answer, or raises with Codex's reason."""
        from codex_agent import exec_command   # the same command line a Codex chat uses

        w = job.worker
        if not w.codex:
            raise RuntimeError("the codex command was not found; install it (npm install -g @openai/codex) "
                               "and sign in with codex login")
        system = WORKER_SYSTEM + f"\n\nYou are the model {w.model or 'Codex'}." \
            + (f"\n\n{SETTINGS.system}" if SETTINGS.system.strip() else "")
        message = f"Context:\n{job.context.strip()}\n\nTask:\n{job.task.strip()}" if job.context.strip() \
            else job.task.strip()
        effort = CLAUDE_EFFORT.get(job.effort, "") or w.effort     # Codex takes Claude's levels: low..max
        cmd = exec_command(w.codex, model=w.model, effort=effort,
                           servers=worker_servers(SETTINGS.raw_mcp_servers, w.label or w.name),
                           instructions=system, subagents=w.subagents, ephemeral=True)
        with tempfile.TemporaryDirectory(prefix="ai-console-worker-") as workdir:
            proc = await asyncio.create_subprocess_exec(
                *cmd, cwd=workdir, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE, limit=64 * 1024 * 1024)
            assert proc.stdin and proc.stdout and proc.stderr
            proc.stdin.write(message.encode("utf-8"))
            await proc.stdin.drain()
            proc.stdin.close()
            err_task = asyncio.create_task(proc.stderr.read())
            texts: list[str] = []
            failed = ""
            try:
                async for raw in proc.stdout:
                    with contextlib.suppress(ValueError):
                        ev = json.loads(raw)
                        item = ev.get("item") or {}
                        if ev.get("type") == "item.started" and item.get("type") == "mcp_tool_call":
                            job.tool_calls += 1
                            job.last_tool = f"{item.get('server', '')}__{item.get('tool', '')}"
                            job.note("tool", f"{job.last_tool}  {_args_text(item.get('arguments'))}")
                            write_status()
                        elif ev.get("type") == "item.completed" and item.get("type") == "mcp_tool_call":
                            res = item.get("result") or {}
                            parts = res.get("content") if isinstance(res, dict) else None
                            shown = "\n".join(str(c.get("text", "")) for c in parts if isinstance(c, dict)) \
                                if isinstance(parts, list) else ""
                            job.note("result", shown or str((item.get("error") or {}).get("message") or "done"))
                        elif ev.get("type") == "item.completed" and item.get("type") == "reasoning":
                            job.note("thinking", str(item.get("text") or ""))
                        elif ev.get("type") == "item.completed" and item.get("type") == "agent_message":
                            texts.append(str(item.get("text") or ""))
                            job.note("text", texts[-1])
                        elif ev.get("type") in ("turn.failed", "error"):
                            failed = str((ev.get("error") or {}).get("message") or ev.get("message") or ev["type"])
                await proc.wait()
            except asyncio.CancelledError:
                with contextlib.suppress(ProcessLookupError):
                    proc.kill()
                await proc.wait()
                raise
            err = (await err_task).decode("utf-8", "replace").strip()
        if failed:
            raise RuntimeError(f"Codex: {failed}")
        if proc.returncode and not texts:
            raise RuntimeError("Codex: " + (err.splitlines()[-1] if err else f"exit code {proc.returncode}"))
        return "\n\n".join(t for t in texts if t.strip())

    async def _work(self, job: Job) -> None:
        agent: AsyncAgent | None = None
        if self._slots is None:                 # (made on this loop, which runs every job)
            self._slots = asyncio.Semaphore(SETTINGS.max_jobs)
        own = None
        if job.worker.max_parallel:
            own = self._worker_slots.setdefault(job.worker.name, asyncio.Semaphore(job.worker.max_parallel))
        try:
            if own is not None:                 # first its own turn, so a waiting job holds no shared slot
                await own.acquire()
            try:
                await self._slots.acquire()
            except BaseException:
                if own is not None:
                    own.release()
                raise
        except asyncio.CancelledError:          # cancelled while it waited
            job.state, job.finished, job.finished_at = "cancelled", time.monotonic(), time.time()
            _log(f"job {job.id} ({job.worker.name}): cancelled while queued")
            write_status()
            write_details(job, force=True)
            return
        now = time.monotonic()
        job.queued_for = now - job.started      # (started was when it was handed out)
        job.state, job.started, job.started_at = "running", now, time.time()
        write_status()
        write_details(job, force=True)
        try:
            registry = await self._tools()
            w = job.worker
            if w.kind in ("claude-code", "codex"):
                answer = await (self._run_claude(job) if w.kind == "claude-code" else self._run_codex(job))
                if answer.strip():
                    job.state, job.answer = "done", scrub(answer)
                else:
                    job.state, job.error = "failed", f"{'Claude Code' if w.kind == 'claude-code' else 'Codex'} answered with nothing"
                return
            system = WORKER_SYSTEM + f"\n\nYou are the model {w.model}." \
                + (f"\n\n{SETTINGS.system}" if SETTINGS.system.strip() else "")
            cfg = Config(base_url=w.base_url, model=w.model, api_key=w.api_key, effort=job.effort or w.effort,
                         system=system, label=w.label)     # no history, no traits: nothing is saved
            errors: list[str] = []

            async def emit(ev: dict[str, Any]) -> None:
                kind = ev["type"]
                if kind in ("tool_call", "done") and job.writing.strip():
                    job.note("text", job.writing)           # what it wrote before the call
                    job.writing = ""
                if kind == "tool_call":
                    job.tool_calls += 1
                    job.last_tool = str(ev.get("name", ""))
                    job.note("tool", f"{job.last_tool}  {_args_text(ev.get('arguments'))}")
                    write_status()
                elif kind == "tool_result":
                    job.note("result", str(ev.get("content", "")))
                elif kind == "delta":
                    job.writing += str(ev.get("content", ""))
                    write_details(job)
                elif kind == "error":
                    errors.append(str(ev.get("message", "")))

            agent = AsyncAgent(cfg, registry, emit)
            message = f"Context:\n{job.context.strip()}\n\nTask:\n{job.task.strip()}" if job.context.strip() \
                else job.task.strip()
            answer = await agent.ask(message)
            if not answer.strip() and not errors:
                # Nothing at all, at once: some servers answer so when busy. One more try.
                _log(f"job {job.id} ({w.name}): empty answer; trying once more")
                await agent.http.aclose()
                agent = AsyncAgent(cfg, registry, emit)
                answer = await agent.ask(message)
            if not answer.strip():
                why = "; ".join(errors) if errors else (
                    "the worker answered with nothing, twice (its server may be busy with another request, "
                    "or the model wrote only reasoning)")
                job.state, job.error = "failed", _short(scrub(why))
            else:
                job.state, job.answer = "done", scrub(answer)
        except asyncio.CancelledError:
            job.state = "cancelled"
        except httpx.ConnectError as e:
            # Nothing answers at the worker's address: most often a local model
            # server that was not started. Say so in words the model can pass on.
            job.state, job.error = "failed", _short(scrub(
                f"nothing answers at {job.worker.base_url} ({e or 'connection refused'}); the worker's model "
                "server is probably not running. The user can start it in AI Console: Start server, next to the "
                "worker on the start page"))
        except Exception as e:  # noqa: BLE001 - reported through job_result
            job.state, job.error = "failed", _short(scrub(f"{type(e).__name__}: {e}"))
        finally:
            self._slots.release()
            if own is not None:
                own.release()
            job.finished, job.finished_at = time.monotonic(), time.time()
            job.writing = ""
            write_status()
            write_details(job, force=True)
            if agent is not None:
                try:
                    await agent.http.aclose()
                except Exception:  # noqa: BLE001
                    pass
            _log(f"job {job.id} ({job.worker.name}): {job.state} after {job.elapsed()}"
                 + (f": {job.error}" if job.error else ""))

    # ---- called from the MCP server's loop
    def running(self) -> int:
        return sum(1 for j in self.jobs.values() if j.state == "running")

    def queued(self) -> int:
        return sum(1 for j in self.jobs.values() if j.state == "queued")

    def shared_demand(self) -> int:
        """Jobs running or waiting for one of the max_jobs slots: a job still waiting for its
        worker's own turn (max_parallel) is not one of them."""
        per: dict[str, int] = {}
        for j in self.unfinished():
            per[j.worker.name] = per.get(j.worker.name, 0) + 1
        return sum(min(n, SETTINGS.workers[name].max_parallel) if name in SETTINGS.workers and
                   SETTINGS.workers[name].max_parallel else n for name, n in per.items())

    def unfinished(self) -> list[Job]:
        return [j for j in self.jobs.values() if j.state in ("queued", "running")]

    def start(self, worker: Worker, task: str, context: str, effort: str = "") -> Job | str:
        with self.lock:
            if self.queued() >= MAX_QUEUED:
                return (f"ERROR: {MAX_QUEUED} jobs are already waiting to start. Collect some results "
                        "(next_result) or cancel jobs (cancel_job), then try again.")
            mine = sum(1 for j in self.unfinished() if j.worker.name == worker.name)
            own_full = bool(worker.max_parallel and mine >= worker.max_parallel)
            waits = own_full or self.shared_demand() >= SETTINGS.max_jobs
            job = Job(id=self.next_id, worker=worker, task=task, context=context, effort=effort)
            self.next_id += 1
            self.jobs[job.id] = job
        job.waits = waits
        write_status()
        write_details(job, force=True)
        job.future = asyncio.run_coroutine_threadsafe(self._work(job), self.loop)
        _log(f"job {job.id} {'queued' if waits else 'started'} on {worker.name}")
        return job

    def find(self, ref: str) -> Job | str:
        m = re.search(r"\d+", str(ref))
        job = self.jobs.get(int(m.group())) if m else None
        if job is None:
            known = ", ".join(str(i) for i in self.jobs) or "none yet"
            return f"ERROR: no job {str(ref)[:40]!r}. Known jobs: {known}."
        return job

    def cancel(self, job: Job) -> None:
        if job.future is not None:
            job.future.cancel()      # cancels the task on the pool's loop

    def close(self, timeout: float = 5.0) -> None:
        """Stop every job and close the tool servers."""
        async def _close() -> None:
            for j in self.jobs.values():
                if j.future is not None:
                    j.future.cancel()
            if self._shutdown is not None:
                self._shutdown.set()
            if self._servers_task is not None:
                try:
                    await asyncio.wait_for(self._servers_task, timeout)
                except BaseException:  # noqa: BLE001
                    pass
        try:
            asyncio.run_coroutine_threadsafe(_close(), self.loop).result(timeout + 1)
        except Exception:  # noqa: BLE001
            pass


POOL: Pool | None = None
_STATUS_LOCK = threading.Lock()
MAX_PROGRESS = 300                       # steps kept per job
PROGRESS_CHARS = 2000                    # of each step


def _args_text(args: Any) -> str:
    """A tool call's arguments in a line: "path: x · pattern: y", or JSON."""
    if isinstance(args, str):
        with contextlib.suppress(ValueError):
            args = json.loads(args)
    if isinstance(args, dict):
        parts = []
        for k, v in args.items():
            v = v if isinstance(v, str) else json.dumps(v, ensure_ascii=False)
            parts.append(f"{k}: {' '.join(v.split())[:300]}")
        return " · ".join(parts)
    return str(args)[:600]


def details_dir() -> str:
    return os.path.join(os.path.dirname(SETTINGS.status_file), "jobs") if SETTINGS.status_file else ""


def control_path() -> str:
    return os.path.join(os.path.dirname(SETTINGS.status_file), "control.json") if SETTINGS.status_file else ""


def write_details(job: "Job", force: bool = False) -> None:
    """jobs/<id>.json: the job in full (task, context, every step so far, the answer). At most
    twice a second while it runs; always when its state changes (force). Never raises."""
    folder = details_dir()
    now = time.time()
    if not folder or (not force and now - job._written < 0.5):
        return
    job._written = now
    data = {"id": job.id, "worker": job.worker.name, "label": job.worker.label, "state": job.state,
            "effort": job.effort, "task": scrub(job.task)[:50_000], "context": scrub(job.context)[:50_000],
            "created_at": job.created_at, "started_at": job.started_at, "finished_at": job.finished_at,
            "tool_calls": job.tool_calls, "progress": job.progress, "writing": scrub(job.writing)[-4000:],
            "answer": scrub(job.answer)[:200_000], "error": scrub(job.error)[:4000],
            "stopped_by_user": job.stopped_by_user}
    try:
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, f"{job.id}.json")
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(data, f)
        os.replace(tmp, path)
    except OSError as e:
        _log(f"cannot write job {job.id}'s details: {type(e).__name__}")


def watch_control() -> None:
    """Stop the jobs the app asks to (control.json: {"cancel": [ids]}), from a thread of its own."""
    path = control_path()
    if not path:
        return
    while True:
        time.sleep(0.3)
        try:
            with open(path, encoding="utf-8") as f:
                ids = json.load(f).get("cancel") or []
            os.remove(path)
        except (OSError, ValueError, AttributeError):
            continue
        for i in ids:
            job = POOL.jobs.get(int(i)) if POOL and str(i).isdigit() else None
            if job is not None and job.state in ("queued", "running"):
                job.stopped_by_user = True
                job.note("note", "Stopped by you in the app.")
                POOL.cancel(job)
                _log(f"job {job.id}: stopped from the app")


def write_status() -> None:
    """Keep SETTINGS.status_file up to date: the workers, and every job with its state and times
    (wall-clock, so the reader can count up a running job's time). Never raises."""
    if not SETTINGS.status_file:
        return
    jobs = []
    for j in list(POOL.jobs.values()) if POOL else []:
        jobs.append({"id": j.id, "worker": j.worker.name, "state": j.state, "effort": j.effort,
                     "task": scrub(j.task.strip())[:300], "created_at": j.created_at,
                     "started_at": j.started_at, "finished_at": j.finished_at,
                     "queued_s": round(j.queued_for, 1), "tool_calls": j.tool_calls, "last_tool": j.last_tool,
                     "error": scrub(j.error)[:300], "answer": scrub(j.answer.strip())[:600],
                     "stopped_by_user": j.stopped_by_user})
    workers = [{"name": w.name, "label": w.label, "model": w.model, "kind": w.kind, "hint": w.hint,
                "max_parallel": w.max_parallel, "subagents": w.subagents} for w in SETTINGS.workers.values()]
    data = {"updated": time.time(), "pid": os.getpid(), "max_jobs": SETTINGS.max_jobs, "workers": workers,
            "jobs": jobs, "details_dir": details_dir(), "control_file": control_path()}
    try:
        with _STATUS_LOCK:
            tmp = SETTINGS.status_file + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(data, f)
            os.replace(tmp, SETTINGS.status_file)
    except OSError as e:
        _log(f"cannot write the status file: {type(e).__name__}")


def pool() -> Pool:
    global POOL
    if POOL is None:
        POOL = Pool()
    return POOL


# --------------------------------------------------------------------------- tools

@mcp.tool()
def list_workers() -> str:
    """List the worker models you can hand tasks to with `delegate`: their names, what each is
    suited to, and (once they have finished some) how long their recent jobs took. Read it
    before sharing out work."""
    if not SETTINGS.workers:
        return "No workers are configured."
    lines = []
    for w in SETTINGS.workers.values():
        line = f"- {w.name}: {w.label}" + (f" (model {w.model})" if w.model not in (w.name, w.label) else "")
        if w.hint:
            line += f". Suited to: {w.hint}"
        if w.subagents:
            line += (". Can use Codex's own sub-agents for parts of a task" if w.kind == "codex"
                     else ". Can use Claude Code's own sub-agents for parts of a task")
        if w.max_parallel:
            line += (f". Takes {w.max_parallel} job at a time (more wait their turn)" if w.max_parallel == 1
                     else f". Takes up to {w.max_parallel} jobs at a time")
        line += (". Effort: low to max (\"off\" is its lowest level, low)" if w.kind in ("claude-code", "codex")
                 else ". Effort: off (no reasoning, fastest) to high")
        times = [j.finished - j.started for j in pool().jobs.values()
                 if j.worker.name == w.name and j.state == "done" and j.finished] if POOL else []
        if times:
            line += (f". Its last {len(times[-3:])} job(s) ran for about "
                     f"{round(sum(times[-3:]) / len(times[-3:]))} s each, not counting time in the queue")
        lines.append(line + ".")
    tools = ("Workers have the tools of this session's MCP servers: "
             + ", ".join(s.name for s in SETTINGS.mcp_servers) + "."
             if SETTINGS.mcp_servers else "Workers have no tools in this session: they can only think and write.")
    return scrub("Workers (use the name with delegate):\n" + "\n".join(lines)
                 + f"\nUp to {SETTINGS.max_jobs} jobs run at once; more wait in a queue and start as others finish."
                 + f"\n{tools}\n{MATCHING}")


@mcp.tool()
def delegate(task: str, worker: str, context: str = "", effort: str = "") -> str:
    """Hand one task to another model (a worker) and return at once with a job id.

    The worker starts a fresh conversation: it sees only `context` and `task`,
    not this conversation, so include everything it needs (file paths, facts,
    the exact output you want). It has the tools of this session's MCP servers
    (list_workers says which; your own built-in tools are not among them),
    and none if the session has none. It answers with the result only.

    Give each worker work that fits it (list_workers says what each is suited
    to): demanding work to the most capable, small and simple work to the
    smaller or local ones.

    `effort` sets how hard the worker thinks about this task: "off" (no
    reasoning: fastest, for lookups, conversions, rewrites, formatting),
    "low", "medium", "high" or "max" (for tricky reasoning or design). Leave it
    out for the worker's usual level. A reasoning model left on its usual level
    may reason at length even about a trivial task.

    Several jobs run at the same time; past the limit, a job waits in a queue
    and starts by itself. Collect results with next_result() (whichever
    finishes first) or job_result(job).
    """
    w = SETTINGS.workers.get(worker.strip())
    if w is None:
        known = ", ".join(SETTINGS.workers) or "none are configured"
        return scrub(f"ERROR: no worker named {worker[:60]!r}. Workers: {known}.")
    if not task.strip():
        return "ERROR: the task is empty."
    level = (effort or "").strip().lower()
    level = {"none": "off", "xhigh": "max", "default": ""}.get(level, level)
    if level and level not in EFFORTS:
        return f"ERROR: effort {effort[:20]!r} is not one of: " + ", ".join(EFFORTS) + " (or leave it out)."
    job = pool().start(w, task, context, level)
    if isinstance(job, str):
        return job
    if job.waits:
        why = (f"{w.name} takes {w.max_parallel} job(s) at a time" if w.max_parallel and
               sum(1 for j in pool().unfinished() if j.worker.name == w.name) > w.max_parallel
               else f"{SETTINGS.max_jobs} jobs are already running or about to")
        return (f"job {job.id} queued for {w.name} ({why}): it starts by itself when there is room. Get its "
                f"result with next_result() or job_result(\"{job.id}\").")
    return (f"job {job.id} started on {w.name}. Get its result with next_result() or "
            f"job_result(\"{job.id}\").")


@mcp.tool()
async def job_result(job: str, wait_seconds: int = 30, offset: int = 0) -> str:
    """Wait up to `wait_seconds` (0-120) for a job, then report it: queued, running, done (with
    the worker's answer), failed (with the reason) or cancelled. Results stay available. A long
    answer comes in parts: pass `offset` (as the cut-off answer says) for the rest."""
    found = pool().find(job)
    if isinstance(found, str):
        return found
    try:
        wait = max(0, min(MAX_WAIT_SECONDS, int(wait_seconds)))
    except (TypeError, ValueError):
        wait = 30
    if found.state in ("queued", "running") and wait:
        await _settle(found, wait)
    if found.state not in ("queued", "running"):
        found.reported = True
    try:
        start = max(0, int(offset))
    except (TypeError, ValueError):
        start = 0
    return scrub(found.status(start if found.state == "done" else 0))


@mcp.tool()
async def next_result(wait_seconds: int = 60) -> str:
    """Wait up to `wait_seconds` (0-120) for the next job to finish, whichever it is, and report
    it (done with the answer, failed or cancelled). Each finished job is given here once, so
    calling it again gives the next one. Use it to take results as they come when several
    jobs are out."""
    try:
        wait = max(0, min(MAX_WAIT_SECONDS, int(wait_seconds)))
    except (TypeError, ValueError):
        wait = 60
    p = pool()
    deadline = time.monotonic() + wait
    while True:
        done = sorted((j for j in p.jobs.values() if j.state not in ("queued", "running") and not j.reported),
                      key=lambda j: j.finished or 0)
        if done:
            done[0].reported = True
            left = len(p.unfinished())
            waiting = sum(1 for j in p.jobs.values() if j.state not in ("queued", "running") and not j.reported)
            notes = [f"{left} job(s) still running or queued"] if left else []
            if waiting:
                notes.append(f"{waiting} more finished, for the next calls")
            return scrub(done[0].status() + (f"\n\n({'; '.join(notes)}.)" if notes else ""))
        pending = p.unfinished()
        if not pending:
            return "No job is running or queued, and every finished job has been reported."
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            still = ", ".join(f"job {j.id} ({j.worker.name}, {j.state} {j.elapsed()})" for j in pending)
            return f"No job finished in {wait} s. Still out: {still}. Call next_result again to keep waiting."
        futures = {asyncio.wrap_future(j.future) for j in pending if j.future is not None}
        await asyncio.wait(futures, timeout=remaining, return_when=asyncio.FIRST_COMPLETED)
        await asyncio.sleep(0.02)      # let the finished job's own bookkeeping complete


async def _settle(job: Job, timeout: float) -> None:
    """Wait up to `timeout` seconds for a job to finish (its result fully recorded)."""
    if job.future is not None:
        # asyncio.wait never cancels what it waits for, so the job runs on after a timeout.
        await asyncio.wait({asyncio.wrap_future(job.future)}, timeout=timeout)
    deadline = time.monotonic() + 2
    while job.state in ("queued", "running") and job.future is not None and job.future.done() \
            and time.monotonic() < deadline:
        await asyncio.sleep(0.02)      # a cancelled job's own bookkeeping is just finishing


@mcp.tool()
async def cancel_job(job: str) -> str:
    """Cancel a running or queued job."""
    found = pool().find(job)
    if isinstance(found, str):
        return found
    if found.state not in ("queued", "running"):
        return f"job {found.id} is not running ({found.state}); nothing to cancel."
    pool().cancel(found)
    await _settle(found, 3)
    if found.state in ("queued", "running"):
        return f"job {found.id} ({found.worker.name}): cancelling."
    return scrub(found.status())


# --------------------------------------------------------------------------- main

def main(argv: list[str] | None = None) -> int:
    global SETTINGS
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True, help="delegate config JSON (see above)")
    ap.add_argument("--http", type=int, default=0, metavar="PORT",
                    help="serve MCP over HTTP on 127.0.0.1:PORT instead of stdio")
    ap.add_argument("--path", default="/mcp", help="with --http: the URL path to serve it at")
    args = ap.parse_args(argv)
    try:
        SETTINGS = Settings.load(args.config)
    except (OSError, ValueError, TypeError) as e:
        _log(f"cannot read the config {args.config}: {type(e).__name__}")
        return 2
    _log(f"{len(SETTINGS.workers)} worker(s): {', '.join(SETTINGS.workers) or 'none'}")
    write_status()                              # the workers, before any job
    threading.Thread(target=watch_control, name="delegate-control", daemon=True).start()
    try:
        if args.http:
            mcp.settings.host = "127.0.0.1"
            mcp.settings.port = args.http
            mcp.settings.streamable_http_path = args.path
            mcp.run(transport="streamable-http")
        else:
            mcp.run(transport="stdio")
    except KeyboardInterrupt:
        pass
    finally:
        if POOL is not None:
            POOL.close()
            # Whatever did not finish ends with this server: say so, rather than leave it "running".
            for j in POOL.jobs.values():
                if j.state in ("queued", "running"):
                    j.state, j.finished_at = "cancelled", time.time()
                    j.error = j.error or "the delegate server ended (the chat's agent stopped)"
                    write_details(j, force=True)
            write_status()
    # Worker threads may still be busy; don't let them hold the exit.
    os._exit(0)


if __name__ == "__main__":
    sys.exit(main())
