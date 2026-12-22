#!/usr/bin/env python3
"""AI Console chat backend that uses OpenAI's Codex CLI (your ChatGPT login).

    python3 codex_agent.py chat --config session.json [--codex /path/to/codex] [--model gpt-6-luna]

Speaks the same JSON-lines chat protocol as agent.py (see its docstring), so
the chat page does not care which backend it is talking to. Each message is one
`codex exec --json` run; the first starts a Codex thread, the next ones go on
with it (`codex exec resume <thread>`), so Codex keeps the whole conversation.
This module only translates Codex's JSONL events into chat protocol events.

What Codex gets to use is the MCP servers ticked for the session, passed on the
command line (no config.toml of yours is read: --ignore-user-config). Codex's
own shell, ChatGPT apps, browser and computer-use tools are switched off, web
search too, and it runs in a read-only sandbox in a folder of its own. Nobody
can answer an approval request from this window, so approvals are off and the
session's MCP tools are approved up front (default_tools_approval_mode).

Model and effort: the model comes from --model (empty: Codex's default), the
effort ("low" to "ultra", Codex's model_reasoning_effort) from the session
config; {"type":"configure"} changes either for the next message. Persistent
mode (the session config's or configure's "persistent": true) runs the model at
its "persistent" level, where it works on one task for hours; it is a setting of
its own, never reached by raising the effort.

Stopping: {"type":"stop"} ends the run of the message being answered. What was
written so far is kept.

Usage: after each message the token counts are sent, and the ChatGPT plan's
limits as Codex recorded them in its session file (rate_limits of its last
"token_count" record).

Saved conversations (the session config's "history" file, see history.py):
every turn is written to it as agent.py does, so a conversation can move
between backends. When the file holds exactly what the Codex thread has seen,
the thread is resumed; otherwise a new one is started and given the earlier
conversation as text in front of the next message.
"""
from __future__ import annotations

import argparse
import asyncio
import base64
import contextlib
import glob
import json
import os
import re
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

import history as saved

Event = dict[str, Any]

# Codex's model_reasoning_effort, lowest first. "persistent" (GPT-6.3-Astra only) has the model work on
# one task for hours, up to a day or two, iterating and testing without waiting for new prompts.
EFFORT_LEVELS = ("low", "medium", "high", "xhigh", "max", "ultra", "persistent")
MAX_TOOL_RESULT_CHARS = 30000
# Codex's own tools that this app does not offer (see the module docstring).
DISABLED_FEATURES = ("shell_tool", "apps", "browser_use", "computer_use", "in_app_browser")

SYSTEM_NOTE = (
    "You are being used through AI Console, a desktop chat window, not a terminal or an IDE. "
    "The only tools you have in this session are the MCP tools listed to you; you cannot run "
    "shell commands, edit files or browse the web here. Files the user attaches arrive inline in "
    "their message; a binary file is given as a path that a tool may be able to open."
)


def log(msg: str) -> None:
    print(msg, file=sys.stderr, flush=True)


def emit(ev: Event) -> None:
    sys.stdout.write(json.dumps(ev) + "\n")
    sys.stdout.flush()


def find_codex() -> str | None:
    env = os.environ.get("AI_CONSOLE_CODEX")
    if env:
        return env
    found = shutil.which("codex")
    if found:
        return found
    for p in ("/opt/homebrew/bin/codex", "/usr/local/bin/codex", os.path.expanduser("~/.local/bin/codex")):
        if os.access(p, os.X_OK):
            return p
    return None


def codex_home() -> str:
    return os.environ.get("CODEX_HOME") or os.path.expanduser("~/.codex")


def _safe_name(s: str) -> str:
    return re.sub(r"[^A-Za-z0-9_-]", "_", s) or "server"


def toml_value(v: Any) -> str:
    """A value for `codex -c key=value` (parsed as TOML)."""
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, (int, float)):
        return str(v)
    if isinstance(v, (list, tuple)):
        return "[" + ", ".join(toml_value(x) for x in v) + "]"
    if isinstance(v, dict):
        return "{ " + ", ".join(f"{json.dumps(str(k))} = {toml_value(x)}" for k, x in v.items()) + " }"
    return json.dumps(str(v))                    # a TOML basic string has JSON's escapes


def mcp_args(servers: list[dict[str, Any]]) -> list[str]:
    """`-c mcp_servers.<name>....` options for the session's MCP servers (agent.py's form)."""
    out: list[str] = []
    for s in servers:
        name = _safe_name(s.get("name", "server"))
        key = f"mcp_servers.{name}"
        if s.get("transport", "stdio") in ("http", "sse"):
            out += ["-c", f"{key}.url={toml_value(s.get('url', ''))}"]
            if s.get("headers"):
                out += ["-c", f"{key}.http_headers={toml_value(s['headers'])}"]
        else:
            out += ["-c", f"{key}.command={toml_value(s.get('command', ''))}",
                    "-c", f"{key}.args={toml_value(list(s.get('args') or []))}"]
            if s.get("env"):
                out += ["-c", f"{key}.env={toml_value(s['env'])}"]
            if s.get("cwd"):
                out += ["-c", f"{key}.cwd={toml_value(s['cwd'])}"]
        if s.get("tools"):                       # optional allow-list of tool names
            out += ["-c", f"{key}.enabled_tools={toml_value(list(s['tools']))}"]
        if s.get("tool_timeout"):                # a tool that waits for the user (code runner approvals)
            out += ["-c", f"{key}.tool_timeout_sec={int(s['tool_timeout'])}"]
        out += ["-c", f'{key}.default_tools_approval_mode="approve"']
    return out


def exec_command(codex: str, *, thread: str = "", model: str = "", effort: str = "", servers=(),
                 instructions: str = SYSTEM_NOTE, images: list[str] | None = None, subagents: bool = False,
                 ephemeral: bool = False) -> list[str]:
    """The `codex exec` command line for one message (the prompt goes to its stdin)."""
    cmd = [codex, "exec"] + (["resume", thread] if thread else [])
    cmd += ["--json", "--skip-git-repo-check", "--ignore-user-config"]
    if not thread:                               # (a resumed thread keeps its sandbox and sub-agent choice)
        cmd += ["--sandbox", "read-only", "--subagents" if subagents else "--no-subagents"]
    if ephemeral:
        cmd += ["--ephemeral"]
    for f in DISABLED_FEATURES:
        cmd += ["--disable", f]
    cmd += ["-c", 'approval_policy="never"', "-c", 'web_search="disabled"',
            "-c", f"developer_instructions={toml_value(instructions)}"]
    cmd += mcp_args(list(servers))
    if model:
        cmd += ["-m", model]
    effort = model_effort(model, effort) if effort in EFFORT_LEVELS else ""
    if effort:
        cmd += ["-c", f'model_reasoning_effort="{effort}"']
    for img in images or []:
        cmd += ["-i", img]
    cmd += ["-"]
    return cmd


def model_effort(model: str, effort: str) -> str:
    """`effort`, or the nearest level below it that `model` has (Codex's model list says which)."""
    if not effort:
        return ""
    try:
        with open(os.path.join(codex_home(), "models_cache.json"), encoding="utf-8") as f:
            models = json.load(f).get("models") or []
    except (OSError, ValueError):
        return effort
    for m in models:
        if m.get("slug") == model:
            have = [lv.get("effort") for lv in m.get("supported_reasoning_levels") or []]
            order = list(EFFORT_LEVELS)
            for level in reversed(order[: order.index(effort) + 1] if effort in order else []):
                if level in have:
                    return level
            return ""
    return effort


def plan_limits(thread: str) -> dict[str, Any] | None:
    """The ChatGPT plan's limits as Codex last recorded them for `thread` (its session file)."""
    if not thread:
        return None
    files = sorted(glob.glob(os.path.join(codex_home(), "sessions", "*", "*", "*", f"*{thread}*.jsonl")))
    if not files:
        return None
    last = None
    try:
        with open(files[-1], encoding="utf-8") as f:
            for line in f:
                if '"rate_limits"' in line:
                    last = line
    except OSError:
        return None
    if not last:
        return None
    with contextlib.suppress(ValueError, AttributeError):
        limits = json.loads(last).get("payload", {}).get("rate_limits") or {}
        windows = {}
        for key in ("primary", "secondary"):
            w = limits.get(key)
            if isinstance(w, dict):
                windows[key] = {"used": float(w.get("used_percent") or 0) / 100.0,
                                "resets_at": w.get("resets_at"), "minutes": w.get("window_minutes")}
        return {"windows": windows, "plan": limits.get("plan_type") or "",
                "reached": limits.get("rate_limit_reached_type") or ""}
    return None


def write_images(attachments: list[dict[str, Any]] | None, folder: str) -> tuple[list[str], str]:
    """Image attachments as files (for -i); the other attachments as text for the prompt."""
    images, texts = [], []
    for i, a in enumerate(attachments or []):
        m = re.match(r"data:image/([^;,]+);base64,(.*)", a.get("data_url") or "", re.DOTALL)
        if a.get("kind") == "image" and m:
            path = os.path.join(folder, f"attachment{i}.{m.group(1).split('+')[0]}")
            with open(path, "wb") as f:
                f.write(base64.b64decode(m.group(2)))
            images.append(path)
        else:
            texts.append(saved.attachment_text(a))
    return images, "\n\n".join(texts)


class StartFailed(RuntimeError):
    """Codex cannot be used (not found, not signed in)."""


HELPERS: list[subprocess.Popen] = []      # servers this chat started itself (stopped when it ends)


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


LONG_LIVED = ("delegate", "sandbox")


async def serve_over_http(servers: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """The app's own servers that hold work in progress, started once for the whole chat and reached
    over HTTP: the delegate (worker jobs) and the code runner (runs waiting for the user's answer).

    Codex opens the session's MCP servers for each message (one `codex exec`
    each) and closes them when its answer is done; started that way, a worker
    job would end with the message that started it (and job numbers start from
    1 again), and so would a run the user has not answered yet. Their
    addresses have a random path, and they listen on 127.0.0.1 only.
    """
    out = []
    for s in servers:
        if s.get("name") not in LONG_LIVED or s.get("transport", "stdio") != "stdio" or not s.get("command"):
            out.append(s)
            continue
        port, path = _free_port(), f"/{secrets.token_urlsafe(16)}/mcp"
        env = dict(os.environ, **(s.get("env") or {}))
        proc = subprocess.Popen([s["command"], *(s.get("args") or []), "--http", str(port), "--path", path],
                                env=env, cwd=s.get("cwd") or None, stdin=subprocess.DEVNULL,
                                stdout=subprocess.DEVNULL)   # its log lines (stderr) go to the chat's log
        HELPERS.append(proc)
        for _ in range(200):
            if proc.poll() is not None:
                break
            with contextlib.suppress(OSError):
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            await asyncio.sleep(0.1)
        else:
            proc.poll()
        if proc.returncode is not None:
            log(f"[mcp] {s['name']}: could not start it over HTTP (exit code {proc.returncode}); "
                "what it is doing ends with each message")
            out.append(s)
            continue
        entry = {"name": s["name"], "transport": "http", "url": f"http://127.0.0.1:{port}{path}"}
        if s.get("tool_timeout"):
            entry["tool_timeout"] = s["tool_timeout"]
        out.append(entry)
    return out


def stop_helpers() -> None:
    for proc in HELPERS:
        if proc.poll() is None:
            proc.terminate()
    for proc in HELPERS:
        with contextlib.suppress(subprocess.TimeoutExpired):
            proc.wait(timeout=8)     # it marks the jobs it was running as ended
        if proc.poll() is None:
            proc.kill()


class CodexSession:
    """One conversation, answered one `codex exec` run at a time."""

    def __init__(self, codex: str, cfg: dict[str, Any], config_path: str, model: str) -> None:
        self.codex = codex
        self.cfg = cfg
        self.model = model
        self.label = cfg.get("label") or ("Codex" + (f" ({model})" if model else ""))
        self.effort = cfg.get("effort") if cfg.get("effort") in EFFORT_LEVELS[:-1] else ""   # (not "persistent")
        self.persistent = bool(cfg.get("persistent"))
        self.servers = list(cfg.get("mcp_servers") or [])
        self.state_dir = Path(config_path).resolve().parent
        self.workdir = self.state_dir / "codex_workspace"   # nothing of the user's to pick up by accident
        self.history = saved.History(cfg.get("history") or "")
        self.link_path = (os.path.join(os.path.dirname(self.history.path), "codex.json")
                          if self.history.path else "")
        self.thread = ""
        self.carry_over = ""
        self.proc: asyncio.subprocess.Process | None = None
        self._stopping = False

    def _save_link(self) -> None:
        if self.link_path:
            with contextlib.suppress(OSError), open(self.link_path, "w", encoding="utf-8") as f:
                json.dump({"thread_id": self.thread, "synced": len(self.history.messages)}, f)

    async def start(self) -> list[str]:
        """Check that Codex can answer, and pick up the saved conversation. Returns the tool names."""
        self.workdir.mkdir(exist_ok=True)
        status = await asyncio.create_subprocess_exec(self.codex, "login", "status", stdout=asyncio.subprocess.PIPE,
                                                      stderr=asyncio.subprocess.STDOUT)
        said = (await status.communicate())[0].decode("utf-8", "replace").strip()
        if status.returncode != 0:
            raise StartFailed(f"Codex is not signed in ({said[:200]}). Run `codex login` in a terminal.")
        log(f"[codex] {said.splitlines()[0] if said else 'signed in'}")
        link = {}
        with contextlib.suppress(OSError, ValueError), open(self.link_path, encoding="utf-8") as f:
            link = json.load(f)
        if link.get("thread_id") and link.get("synced") == len(self.history.messages) and self.history.messages:
            self.thread = link["thread_id"]
            log("[codex] continuing its thread of this conversation")
        elif self.history.messages:
            self.carry_over = saved.transcript(self.history.messages)
            log(f"[codex] continuing a saved conversation ({len(self.history.messages)} messages) in a new Codex thread")
        self.servers = await serve_over_http(self.servers)
        return await self._tool_names()

    async def _tool_names(self) -> list[str]:
        """What the MCP servers offer (opened once here, as Codex will open them for each message)."""
        if not self.servers:
            return []
        try:
            from agent import MCPServerConfig, open_servers
        except Exception as e:  # noqa: BLE001 - the chat works without the count
            log(f"[mcp] cannot list the tools here ({type(e).__name__}); Codex opens the servers itself")
            return []
        names: list[str] = []
        try:
            async with open_servers([MCPServerConfig.from_json(s) for s in self.servers], log) as registry:
                names = list(registry.names)
        except Exception as e:  # noqa: BLE001
            log(f"[mcp] could not open the servers to list their tools: {type(e).__name__}: {e}")
        return names

    def configure(self, msg: dict[str, Any]) -> Event:
        if isinstance(msg.get("model"), str):
            self.model = msg["model"]
        if "effort" in msg:
            self.effort = msg["effort"] if msg.get("effort") in EFFORT_LEVELS[:-1] else ""
        if "persistent" in msg:
            self.persistent = bool(msg["persistent"])
        if isinstance(msg.get("label"), str) and msg["label"]:
            self.label = msg["label"]
        log(f"[codex] from the next message: model {self.model or 'its default'}"
            + (", persistent mode" if self.persistent else f", effort {self.effort}" if self.effort else ""))
        return {"type": "configured", "model": self.model, "label": self.label, "effort": self.effort, "tools": []}

    async def interrupt(self) -> None:
        if self.proc and self.proc.returncode is None:
            self._stopping = True
            with contextlib.suppress(ProcessLookupError):
                self.proc.terminate()

    async def ask(self, text: str, attachments: list[dict[str, Any]] | None, notes: list[str] | None = None) -> None:
        """Run one user turn, emitting chat protocol events up to and including "done"."""
        self._stopping = False
        self.history.append(saved.user_message(text, attachments, notes))
        extras = {"_model": self.label}
        # Codex numbers a message's items from 1 again ("item_1") each time: made unique in this chat.
        turn = f"m{len(self.history.messages)}-"
        with tempfile.TemporaryDirectory(prefix="ai-console-codex-") as tmp:
            images, attached = write_images(attachments, tmp)
            prompt = text + saved.notes_text(notes) + (("\n\n" + attached) if attached else "")
            if self.carry_over:
                prompt = ("[This chat is being continued from a saved conversation. What was said so far:]\n\n"
                          + self.carry_over + "\n\n[End of the saved conversation. The user's new message follows.]\n\n"
                          + prompt)
            cmd = exec_command(self.codex, thread=self.thread, model=self.model,
                               effort="persistent" if self.persistent else self.effort,
                               servers=self.servers, images=images)
            self.proc = await asyncio.create_subprocess_exec(
                *cmd, cwd=self.workdir, stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.PIPE, limit=64 * 1024 * 1024)
            assert self.proc.stdin and self.proc.stdout and self.proc.stderr
            self.proc.stdin.write(prompt.encode("utf-8"))
            await self.proc.stdin.drain()
            self.proc.stdin.close()
            err_task = asyncio.create_task(self.proc.stderr.read())

            text_buf = ""                            # the answer so far, since the last tool call
            calling: dict[str, Any] | None = None    # the saved message collecting tool calls
            failed = ""
            usage: dict[str, Any] = {}
            async for raw in self.proc.stdout:
                try:
                    ev = json.loads(raw)
                except ValueError:
                    continue
                kind = ev.get("type")
                item = ev.get("item") or {}
                itype = item.get("type")
                if kind == "thread.started" and ev.get("thread_id"):
                    self.thread = ev["thread_id"]
                elif kind == "item.started" and itype == "mcp_tool_call":
                    name = f"{item.get('server', '')}__{item.get('tool', '')}"
                    args = item.get("arguments") if isinstance(item.get("arguments"), dict) else {}
                    call = {"id": turn + str(item.get("id", "")), "type": "function",
                            "function": {"name": name, "arguments": json.dumps(args)}}
                    if calling is None:
                        calling = {"role": "assistant", "content": text_buf or None, "tool_calls": [], **extras}
                        self.history.messages.append(calling)
                        text_buf = ""
                    calling["tool_calls"].append(call)
                    self.history.save()
                    emit({"type": "tool_call", "id": call["id"], "name": name, "arguments": args})
                elif kind == "item.completed" and itype == "mcp_tool_call":
                    if item.get("error"):
                        result = "ERROR: " + str((item["error"] or {}).get("message", item["error"]))
                    else:
                        parts = ((item.get("result") or {}).get("content")) or []
                        result = "\n".join(p.get("text", "") for p in parts if isinstance(p, dict)) or \
                            json.dumps(item.get("result"))
                    result = result[:MAX_TOOL_RESULT_CHARS]
                    name = f"{item.get('server', '')}__{item.get('tool', '')}"
                    emit({"type": "tool_result", "id": turn + str(item.get("id", "")), "name": name, "content": result})
                    self.history.append({"role": "tool", "tool_call_id": turn + str(item.get("id", "")), "content": result})
                    calling = None
                elif kind == "item.completed" and itype == "reasoning" and item.get("text"):
                    emit({"type": "thinking", "content": item["text"]})
                elif kind == "item.completed" and itype == "agent_message" and item.get("text"):
                    piece = ("\n\n" if text_buf else "") + item["text"]
                    text_buf += piece
                    emit({"type": "delta", "content": piece})
                elif kind == "turn.completed":
                    usage = ev.get("usage") or {}
                elif kind in ("turn.failed", "error"):
                    failed = str((ev.get("error") or {}).get("message") or ev.get("message") or kind)
            await self.proc.wait()
            stderr = (await err_task).decode("utf-8", "replace").strip()
        if stderr:
            for line in stderr.splitlines()[-8:]:
                log(f"[codex] {line}")
        if usage:
            emit({"type": "usage", "tokens": {"input": int(usage.get("input_tokens") or 0),
                                              "output": int(usage.get("output_tokens") or 0)}})
        limits = plan_limits(self.thread)
        if limits:
            emit({"type": "usage", "codex_plan": limits})

        if self._stopping:
            for missing in saved.close_tool_calls(self.history.messages, saved.STOPPED):
                self.history.append(missing)
            self.history.append(saved.stopped_message(text_buf, extras))
            emit({"type": "stopped"})
        elif failed or (self.proc.returncode and not text_buf):
            why = failed or (stderr.splitlines()[-1] if stderr else f"codex exited with {self.proc.returncode}")
            emit({"type": "error", "message": why})
            self.history.append({"role": "assistant", "content": f"[No reply: {why}]", "_error": why})
        else:
            self.history.append({"role": "assistant", "content": text_buf, **extras})
            self.carry_over = ""                   # the thread has it now
        self._save_link()
        emit({"type": "done", "content": text_buf})

    async def stop(self) -> None:
        await self.interrupt()


async def chat_main(codex: str, cfg: dict[str, Any], config_path: str, model: str) -> int:
    session = CodexSession(codex, cfg, config_path, model)
    try:
        tools = await session.start()
    except Exception as e:  # noqa: BLE001 - reported to the log; the page shows that the agent ended
        log(f"error: {e}")
        return 1
    emit({"type": "ready", "model": model or "codex", "tools": tools})

    async def run_turn(msg: dict[str, Any]) -> None:
        try:
            await session.ask(msg.get("content", ""), msg.get("attachments") or None, msg.get("notes") or None)
        except Exception as e:  # noqa: BLE001
            emit({"type": "error", "message": f"{type(e).__name__}: {e}"})
            emit({"type": "done", "content": ""})

    loop = asyncio.get_running_loop()
    turn: asyncio.Task[None] | None = None
    while True:
        line = await loop.run_in_executor(None, sys.stdin.readline)
        if not line:                          # stdin closed: the app went away
            break
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError:
            emit({"type": "error", "message": f"bad JSON on stdin: {line[:80]}"})
            continue
        busy = turn is not None and not turn.done()
        if msg.get("type") == "stop":
            if busy:
                await session.interrupt()
        elif busy:
            emit({"type": "error", "message": "still answering the previous message"})
        elif msg.get("type") == "configure":
            emit(session.configure(msg))
        elif msg.get("type") == "reset":
            session.history.clear()
            session.thread = session.carry_over = ""
        elif msg.get("type") == "user":
            turn = asyncio.create_task(run_turn(msg))
    if turn is not None and not turn.done():
        await session.interrupt()
        with contextlib.suppress(Exception):
            await asyncio.wait_for(turn, 5)
    return 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("mode", choices=["chat"])
    p.add_argument("--config", help="session config JSON (default: $AI_CONSOLE_CONFIG)")
    p.add_argument("--codex", help="path of the codex CLI (default: searched for)")
    p.add_argument("--model", default="", help="Codex model, e.g. gpt-6-luna (default: Codex's own)")
    a = p.parse_args(argv)
    config_path = a.config or os.environ.get("AI_CONSOLE_CONFIG")
    if not config_path:
        log("error: no session config (--config or $AI_CONSOLE_CONFIG)")
        return 2
    with open(config_path, encoding="utf-8") as f:
        cfg = json.load(f)
    codex = a.codex or find_codex()
    if not codex:
        log("error: the `codex` CLI was not found. Install it (npm install -g @openai/codex) and sign in "
            "with `codex login`, or set its path in Settings.")
        return 2
    log(f"[codex] using {codex}" + (f", model {a.model}" if a.model else ""))
    code = 1
    try:
        code = asyncio.run(chat_main(codex, cfg, config_path, a.model))
    except KeyboardInterrupt:
        pass
    finally:
        sys.stdout.flush()
        stop_helpers()
    os._exit(code)


if __name__ == "__main__":
    sys.exit(main())
