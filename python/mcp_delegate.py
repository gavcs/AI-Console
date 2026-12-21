#!/usr/bin/env python3
"""Delegate MCP server (stdio): lets the session's main model hand tasks to "workers".

A worker is another model, possibly from another provider (OpenAI, a local
server, any OpenAI-compatible API). Each task runs as its own agent
conversation through agent.py (Config + AsyncAgent + ToolRegistry), so a
worker can use MCP tools just like the main session.

    python3 mcp_delegate.py --config delegate.json

Config file (JSON), written by the app:
  {
    "workers": [
      {"name": "gpt-5-mini", "label": "OpenAI · gpt-5-mini",
       "base_url": "https://api.openai.com/v1", "api_key": "sk-...",
       "model": "gpt-5-mini", "effort": ""}
    ],
    "mcp_servers": [ ...same entries as "mcp_servers" in agent.py's session config... ],
    "max_jobs": 4,                       (optional: how many jobs may run at once)
    "system": "optional extra system prompt for workers"
  }
`name` is unique; `api_key` may be empty. API keys are never printed, logged or
returned: any text that leaves this process has them blanked out.

Tools:
  list_workers()                                  who can take a task
  delegate(task, worker, context="")              start a job; returns its id at once
  job_result(job, wait_seconds=30)                wait up to 0..120 s, then report its status
  cancel_job(job)                                 stop a running job

Why jobs instead of one blocking call: an MCP client may drop or fail a call
that runs for minutes (Claude Code in headless mode does), so every call here
returns quickly and the main model polls job_result.

The workers run on an event loop of their own, in a background thread, so a
long job never holds up this server's replies. The tools of `mcp_servers` are
opened once, when the first job starts, and shared by every job.

stdout is the MCP protocol; log lines go to stderr.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import re
import sys
import threading
import time
from dataclasses import dataclass, field
from typing import Any

from mcp.server.fastmcp import FastMCP

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from agent import AsyncAgent, Config, MCPServerConfig, ToolRegistry, open_servers  # noqa: E402

MAX_RESULT_CHARS = 20000     # cap on a worker's answer as returned to the main model
MAX_WAIT_SECONDS = 120
MAX_ERROR_CHARS = 400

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


@dataclass
class Settings:
    workers: dict[str, Worker] = field(default_factory=dict)
    mcp_servers: list[MCPServerConfig] = field(default_factory=list)
    max_jobs: int = 4
    system: str = ""
    secrets: list[str] = field(default_factory=list)   # every api_key, to blank out of any output

    @classmethod
    def load(cls, path: str) -> "Settings":
        with open(path, encoding="utf-8") as f:
            raw = json.load(f)
        s = cls(mcp_servers=[MCPServerConfig.from_json(m) for m in raw.get("mcp_servers", [])],
                max_jobs=max(1, int(raw.get("max_jobs", 4) or 4)),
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
                                     model=str(w["model"]), api_key=key, effort=str(w.get("effort", "") or ""))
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
    started: float = field(default_factory=time.monotonic)
    finished: float | None = None
    state: str = "running"              # running | done | failed | cancelled
    answer: str = ""
    error: str = ""
    tool_calls: int = 0
    last_tool: str = ""
    future: Any = None                  # concurrent.futures.Future of the run, on the pool's loop

    def elapsed(self) -> str:
        secs = int((self.finished or time.monotonic()) - self.started)
        return f"{secs} s" if secs < 120 else f"{secs // 60} min {secs % 60} s"

    def status(self) -> str:
        head = f"job {self.id} ({self.worker.name})"
        if self.state == "running":
            tools = f"; {self.tool_calls} tool call(s) so far" if self.tool_calls else ""
            last = f" (last: {self.last_tool})" if self.last_tool else ""
            return f"{head}: running for {self.elapsed()}{tools}{last}. Ask again with job_result to wait more."
        if self.state == "done":
            answer = self.answer.strip() or "(the worker gave an empty answer)"
            if len(answer) > MAX_RESULT_CHARS:
                answer = answer[:MAX_RESULT_CHARS] + f"\n...[truncated {len(answer) - MAX_RESULT_CHARS} chars]"
            return f"{head}: done in {self.elapsed()}.\n\n{answer}"
        if self.state == "failed":
            return f"{head}: failed after {self.elapsed()}: {self.error}"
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
    async def _work(self, job: Job) -> None:
        agent: AsyncAgent | None = None
        try:
            registry = await self._tools()
            w = job.worker
            system = WORKER_SYSTEM + (f"\n\n{SETTINGS.system}" if SETTINGS.system.strip() else "")
            cfg = Config(base_url=w.base_url, model=w.model, api_key=w.api_key, effort=w.effort,
                         system=system, label=w.label)     # no history, no traits: nothing is saved
            errors: list[str] = []

            async def emit(ev: dict[str, Any]) -> None:
                if ev["type"] == "tool_call":
                    job.tool_calls += 1
                    job.last_tool = str(ev.get("name", ""))
                elif ev["type"] == "error":
                    errors.append(str(ev.get("message", "")))

            agent = AsyncAgent(cfg, registry, emit)
            message = f"Context:\n{job.context.strip()}\n\nTask:\n{job.task.strip()}" if job.context.strip() \
                else job.task.strip()
            answer = await agent.ask(message)
            if not answer.strip() and errors:
                job.state, job.error = "failed", _short(scrub("; ".join(errors)))
            else:
                job.state, job.answer = "done", scrub(answer)
        except asyncio.CancelledError:
            job.state = "cancelled"
        except Exception as e:  # noqa: BLE001 - reported through job_result
            job.state, job.error = "failed", _short(scrub(f"{type(e).__name__}: {e}"))
        finally:
            job.finished = time.monotonic()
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

    def start(self, worker: Worker, task: str, context: str) -> Job | str:
        with self.lock:
            if self.running() >= SETTINGS.max_jobs:
                return (f"ERROR: {SETTINGS.max_jobs} jobs are already running (the most allowed). "
                        "Wait for one with job_result, or cancel one with cancel_job, then try again.")
            job = Job(id=self.next_id, worker=worker, task=task, context=context)
            self.next_id += 1
            self.jobs[job.id] = job
        job.future = asyncio.run_coroutine_threadsafe(self._work(job), self.loop)
        _log(f"job {job.id} started on {worker.name}")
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


def pool() -> Pool:
    global POOL
    if POOL is None:
        POOL = Pool()
    return POOL


# --------------------------------------------------------------------------- tools

@mcp.tool()
def list_workers() -> str:
    """List the worker models you can hand tasks to with `delegate` (name, then a description)."""
    if not SETTINGS.workers:
        return "No workers are configured."
    lines = [f"- {w.name}: {w.label}" + (f" (model {w.model})" if w.model not in (w.name, w.label) else "")
             for w in SETTINGS.workers.values()]
    return scrub("Workers (use the name with delegate):\n" + "\n".join(lines)
                 + f"\nUp to {SETTINGS.max_jobs} jobs can run at once.")


@mcp.tool()
def delegate(task: str, worker: str, context: str = "") -> str:
    """Hand one task to another model (a worker) and return at once with a job id.

    The worker starts a fresh conversation: it sees only `context` and `task`,
    not this conversation, so include everything it needs (file paths, facts,
    the exact output you want). It can use the same tools as you. It answers
    with the result only. Collect the result with job_result(job) - call it
    again while it says "running". Several jobs can run at the same time.
    """
    w = SETTINGS.workers.get(worker.strip())
    if w is None:
        known = ", ".join(SETTINGS.workers) or "none are configured"
        return scrub(f"ERROR: no worker named {worker[:60]!r}. Workers: {known}.")
    if not task.strip():
        return "ERROR: the task is empty."
    job = pool().start(w, task, context)
    if isinstance(job, str):
        return job
    return f"job {job.id} started on {w.name}. Get its result with job_result(\"{job.id}\")."


@mcp.tool()
async def job_result(job: str, wait_seconds: int = 30) -> str:
    """Wait up to `wait_seconds` (0-120) for a job, then report it: running, done (with the
    worker's answer), failed (with the reason) or cancelled. Results stay available."""
    found = pool().find(job)
    if isinstance(found, str):
        return found
    try:
        wait = max(0, min(MAX_WAIT_SECONDS, int(wait_seconds)))
    except (TypeError, ValueError):
        wait = 30
    if found.state == "running" and wait:
        await _settle(found, wait)
    return scrub(found.status())


async def _settle(job: Job, timeout: float) -> None:
    """Wait up to `timeout` seconds for a job to finish (its result fully recorded)."""
    if job.future is not None:
        # asyncio.wait never cancels what it waits for, so the job runs on after a timeout.
        await asyncio.wait({asyncio.wrap_future(job.future)}, timeout=timeout)
    deadline = time.monotonic() + 2
    while job.state == "running" and job.future is not None and job.future.done() \
            and time.monotonic() < deadline:
        await asyncio.sleep(0.02)      # a cancelled job's own bookkeeping is just finishing


@mcp.tool()
async def cancel_job(job: str) -> str:
    """Cancel a running job."""
    found = pool().find(job)
    if isinstance(found, str):
        return found
    if found.state != "running":
        return f"job {found.id} is not running ({found.state}); nothing to cancel."
    pool().cancel(found)
    await _settle(found, 3)
    if found.state == "running":
        return f"job {found.id} ({found.worker.name}): cancelling."
    return scrub(found.status())


# --------------------------------------------------------------------------- main

def main(argv: list[str] | None = None) -> int:
    global SETTINGS
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True, help="delegate config JSON (see above)")
    args = ap.parse_args(argv)
    try:
        SETTINGS = Settings.load(args.config)
    except (OSError, ValueError, TypeError) as e:
        _log(f"cannot read the config {args.config}: {type(e).__name__}")
        return 2
    _log(f"{len(SETTINGS.workers)} worker(s): {', '.join(SETTINGS.workers) or 'none'}")
    try:
        mcp.run(transport="stdio")
    except KeyboardInterrupt:
        pass
    finally:
        if POOL is not None:
            POOL.close()
    # Worker threads may still be busy; don't let them hold the exit.
    os._exit(0)


if __name__ == "__main__":
    sys.exit(main())
