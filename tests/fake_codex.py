#!/usr/bin/env python3
"""A stand-in for the `codex` CLI (OpenAI Codex), for tests.

Speaks the parts python/codex_agent.py and mcp_delegate.py use, in the form
codex-cli 0.179 does:
  codex login status                 exit 0 ("Logged in using ChatGPT"), or 1 if $FAKE_CODEX_LOGGED_OUT
  codex exec [resume <thread>] --json ... -
      reads the prompt from stdin and prints JSONL events: thread.started,
      turn.started, item.* and turn.completed (with usage); it also writes a
      session file under $CODEX_HOME/sessions/ with a token_count record that
      has the plan's rate_limits, as the real one does.

What a run does depends on the prompt:
  (default)   answers "codex says: <the prompt's last line>"
  "tool"      calls the first MCP server given with -c mcp_servers.<name>... (tool "lookup") first
  "slow"      writes nothing for 30 s (so that a test can stop it)
  "fail"      reports turn.failed

Every run is appended to $FAKE_CODEX_CAPTURE (a JSON list of {"argv", "stdin"}).
"""
import json
import os
import sys
import time
import uuid

argv = sys.argv[1:]


def out(obj):
    sys.stdout.write(json.dumps(obj) + "\n")
    sys.stdout.flush()


if argv[:2] == ["login", "status"]:
    if os.environ.get("FAKE_CODEX_LOGGED_OUT"):
        print("Not logged in")
        sys.exit(1)
    print("Logged in using ChatGPT")
    sys.exit(0)

if not argv or argv[0] != "exec":
    print(f"fake codex: unsupported command {argv}", file=sys.stderr)
    sys.exit(2)

prompt = sys.stdin.read()
cap_path = os.environ.get("FAKE_CODEX_CAPTURE")
if cap_path:
    runs = []
    if os.path.exists(cap_path):
        with open(cap_path, encoding="utf-8") as f:
            runs = json.load(f)
    runs.append({"argv": argv, "stdin": prompt})
    with open(cap_path, "w", encoding="utf-8") as f:
        json.dump(runs, f, indent=2)

thread = argv[2] if len(argv) > 2 and argv[1] == "resume" else str(uuid.uuid4())
out({"type": "thread.started", "thread_id": thread})
out({"type": "turn.started"})

if "fail" in prompt:
    out({"type": "turn.failed", "error": {"message": "the fake codex was asked to fail"}})
    sys.exit(1)
if "slow" in prompt:
    time.sleep(30)

servers = [a.split("=", 1)[0].split(".")[1] for a in argv
           if a.startswith("mcp_servers.") and (".command=" in a or ".url=" in a)]
if "tool" in prompt and servers:
    call = {"id": "item_1", "type": "mcp_tool_call", "server": servers[0], "tool": "lookup",
            "arguments": {"q": "x"}, "result": None, "error": None, "status": "in_progress"}
    out({"type": "item.started", "item": call})
    out({"type": "item.completed", "item": {**call, "status": "completed",
                                            "result": {"content": [{"type": "text", "text": "found x"}]}}})

last = prompt.strip().splitlines()[-1] if prompt.strip() else ""
out({"type": "item.completed", "item": {"id": "item_2", "type": "agent_message", "text": f"codex says: {last}",
                                        "phase": "final_answer"}})
out({"type": "turn.completed", "usage": {"input_tokens": 1000, "cached_input_tokens": 800, "output_tokens": 12,
                                         "reasoning_output_tokens": 0}})

# The session file, with the plan's limits as the real one records them.
if "--ephemeral" not in argv:
    home = os.environ.get("CODEX_HOME") or os.path.expanduser("~/.codex")
    folder = os.path.join(home, "sessions", "2026", "01", "01")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, f"rollout-2026-01-01T00-00-00-{thread}.jsonl"), "a", encoding="utf-8") as f:
        f.write(json.dumps({"type": "event_msg", "payload": {"type": "token_count", "rate_limits": {
            "limit_id": "codex", "primary": {"used_percent": 12.0, "window_minutes": 300, "resets_at": 1800000000},
            "secondary": {"used_percent": 30.0, "window_minutes": 10080, "resets_at": 1800500000},
            "plan_type": "plus", "rate_limit_reached_type": None}}}) + "\n")
