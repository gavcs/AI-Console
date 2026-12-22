#!/usr/bin/env python3
"""Checks for python/codex_agent.py (OpenAI Codex as a chat backend), against tests/fake_codex.py.

    python3 tests/codex_checks.py <project root> <temp dir>

Prints one "  ok: ..." or "  FAILED: ..." line per check; exit code 0 if all passed.
"""
import json
import os
import subprocess
import sys
import time

ROOT, TMP = sys.argv[1], sys.argv[2]
os.makedirs(TMP, exist_ok=True)
FAKE = os.path.join(ROOT, "tests", "fake_codex.py")
CAP = os.path.join(TMP, "codex_cap.json")
failures = 0


def check(ok, what):
    global failures
    print(f"  {'ok' if ok else 'FAILED'}: {what}")
    if not ok:
        failures += 1


def runs():
    with open(CAP, encoding="utf-8") as f:
        return json.load(f)


def opt(argv, name):
    return argv[argv.index(name) + 1] if name in argv else None


class Agent:
    def __init__(self, cfg_path, model="gpt-6-luna", env=None):
        self.p = subprocess.Popen(
            [sys.executable, os.path.join(ROOT, "python", "codex_agent.py"), "chat", "--config", cfg_path,
             "--codex", FAKE, "--model", model],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(os.path.join(TMP, "codex_agent.log"), "a"),
            text=True, env={**os.environ, "CODEX_HOME": os.path.join(TMP, "codex_home"), "FAKE_CODEX_CAPTURE": CAP,
                            **(env or {})})

    def send(self, obj):
        self.p.stdin.write(json.dumps(obj) + "\n")
        self.p.stdin.flush()

    def read_until(self, kinds, timeout=30):
        events, end = [], time.time() + timeout
        while time.time() < end:
            line = self.p.stdout.readline()
            if not line:
                break
            ev = json.loads(line)
            events.append(ev)
            if ev["type"] in kinds:
                break
        return events

    def close(self):
        self.p.stdin.close()
        self.p.wait(10)


def main():
    # Codex's model list, as it keeps it: which effort levels each model has.
    home = os.path.join(TMP, "codex_home")
    os.makedirs(home, exist_ok=True)
    levels = lambda *names: [{"effort": n} for n in names]
    with open(os.path.join(home, "models_cache.json"), "w") as f:
        json.dump({"models": [
            {"slug": "gpt-6.3-astra", "visibility": "list",
             "supported_reasoning_levels": levels("low", "medium", "high", "xhigh", "max", "ultra", "persistent")},
            {"slug": "gpt-6-luna", "visibility": "list",
             "supported_reasoning_levels": levels("low", "medium", "high", "xhigh", "max")},
            {"slug": "gpt-5.6-luna", "visibility": "list",
             "supported_reasoning_levels": levels("low", "medium", "high", "xhigh", "max")}]}, f)
    hist = os.path.join(TMP, "codex_hist")
    os.makedirs(hist, exist_ok=True)
    cfg = os.path.join(TMP, "codex_session.json")
    with open(cfg, "w") as f:
        json.dump({"history": os.path.join(hist, "messages.json"), "label": "Codex GPT-6-Luna", "effort": "high",
                   "mcp_servers": [{"name": "demo", "transport": "stdio", "command": sys.executable,
                                    "args": [os.path.join(ROOT, "python", "mcp_files.py"), "--root", TMP],
                                    "env": {"DEMO_TOKEN": "abc"}}]}, f)

    a = Agent(cfg)
    ready = a.read_until({"ready"})
    check(ready and ready[-1]["type"] == "ready" and "demo__list_dir" in ready[-1].get("tools", []),
          "starts once Codex is signed in, and lists the MCP servers' tools")

    a.send({"type": "user", "content": "Please use the tool, then answer."})
    ev = a.read_until({"done"})
    kinds = [e["type"] for e in ev]
    check(["tool_call", "tool_result", "delta"] == [k for k in kinds if k in ("tool_call", "tool_result", "delta")],
          "a turn: the MCP tool call, its result, then the answer")
    call = next(e for e in ev if e["type"] == "tool_call")
    result = next(e for e in ev if e["type"] == "tool_result")
    check(call["name"] == "demo__lookup" and call["arguments"] == {"q": "x"} and result["content"] == "found x",
          "the tool call by its server and tool, and the result's text")
    usage = [e for e in ev if e["type"] == "usage"]
    check(any(u.get("tokens") == {"input": 1000, "output": 12} for u in usage), "the turn's token counts are sent")
    plan = next((u["codex_plan"] for u in usage if "codex_plan" in u), {})
    check(plan.get("plan") == "plus" and abs(plan["windows"]["primary"]["used"] - 0.12) < 1e-9
          and plan["windows"]["secondary"]["minutes"] == 10080,
          "...and the ChatGPT plan's limits from Codex's session file")

    first = runs()[-1]["argv"]
    check(first[:2] == ["exec", "--json"] and "--ignore-user-config" in first and opt(first, "--sandbox") == "read-only"
          and "--no-subagents" in first and first[-1] == "-",
          "codex exec: JSON events, none of the user's config, a read-only sandbox, no sub-agents, prompt on stdin")
    disabled = [first[i + 1] for i, x in enumerate(first) if x == "--disable"]
    configs = [first[i + 1] for i, x in enumerate(first) if x == "-c"]
    check({"shell_tool", "apps", "browser_use", "computer_use"} <= set(disabled)
          and 'approval_policy="never"' in configs and 'web_search="disabled"' in configs,
          "Codex's own shell, apps, browser and web search are off, and nothing waits for an approval")
    check(f'mcp_servers.demo.command="{sys.executable}"' in configs
          and any(c.startswith("mcp_servers.demo.args=[") for c in configs)
          and 'mcp_servers.demo.env={ "DEMO_TOKEN" = "abc" }' in configs
          and 'mcp_servers.demo.default_tools_approval_mode="approve"' in configs,
          "the session's MCP server is passed on the command line, its tools approved")
    check(opt(first, "-m") == "gpt-6-luna" and 'model_reasoning_effort="high"' in configs
          and any(c.startswith("developer_instructions=") and "AI Console" in c for c in configs),
          "with the model, the effort and a note on where it runs")

    a.send({"type": "user", "content": "And the second question."})
    ev = a.read_until({"done"})
    second = runs()[-1]["argv"]
    link = json.load(open(os.path.join(hist, "codex.json")))
    check(second[:3] == ["exec", "resume", link["thread_id"]] and link["synced"] == 6
          and "--sandbox" not in second,
          "the next message resumes the same Codex thread")
    saved = json.load(open(os.path.join(hist, "messages.json")))["messages"]
    check([m["role"] for m in saved] == ["user", "assistant", "tool", "assistant", "user", "assistant"]
          and saved[1]["tool_calls"][0]["function"]["name"] == "demo__lookup"
          and saved[-1]["content"] == "codex says: And the second question." and saved[-1]["_model"] == "Codex GPT-6-Luna",
          "the conversation is saved as the other backends save it")

    a.send({"type": "configure", "model": "gpt-5.6-luna", "effort": "low", "label": "Codex GPT-5.6-Luna"})
    ev = a.read_until({"configured"})
    a.send({"type": "user", "content": "third"})
    a.read_until({"done"})
    third = runs()[-1]["argv"]
    configs = [third[i + 1] for i, x in enumerate(third) if x == "-c"]
    check(ev[-1]["type"] == "configured" and opt(third, "-m") == "gpt-5.6-luna" and 'model_reasoning_effort="low"' in configs,
          "configure: another model and effort for the next message")

    for model, wanted, got in (("gpt-6.3-astra", "persistent", "persistent"), ("gpt-6-luna", "persistent", "max"),
                               ("gpt-6-luna", "ultra", "max"), ("gpt-6.3-astra", "max", "max")):
        # Persistent is a box of its own ("persistent": true), never an effort level.
        a.send({"type": "configure", "model": model, **({"persistent": True} if wanted == "persistent"
                                                        else {"persistent": False, "effort": wanted})})
        a.read_until({"configured"})
        a.send({"type": "user", "content": "effort check"})
        a.read_until({"done"})
        argv = runs()[-1]["argv"]
        check(f'model_reasoning_effort="{got}"' in [argv[i + 1] for i, x in enumerate(argv) if x == "-c"],
              f"{wanted} on {model} runs as {got}")
    a.send({"type": "configure", "effort": "persistent"})     # not a level: ignored
    a.read_until({"configured"})
    a.send({"type": "user", "content": "effort check"})
    a.read_until({"done"})
    argv = runs()[-1]["argv"]
    check('model_reasoning_effort="persistent"' not in [argv[i + 1] for i, x in enumerate(argv) if x == "-c"],
          "persistent cannot be reached as an effort level")

    a.send({"type": "user", "content": "a slow one"})
    time.sleep(1.0)
    a.send({"type": "stop"})
    ev = a.read_until({"done"}, timeout=15)
    check("stopped" in [e["type"] for e in ev], "stop ends the run of the message being answered")

    a.send({"type": "user", "content": "please fail"})
    ev = a.read_until({"done"})
    check(any(e["type"] == "error" and "asked to fail" in e["message"] for e in ev), "a failed turn is reported")
    a.close()

    # With workers: the delegate is started once, over HTTP, so its jobs outlive each message.
    dcfg = os.path.join(TMP, "delegate.json")
    with open(dcfg, "w") as f:
        json.dump({"workers": [], "mcp_servers": [], "status_file": os.path.join(TMP, "delegate_jobs.json")}, f)
    cfg2 = os.path.join(TMP, "codex_session2.json")
    with open(cfg2, "w") as f:
        json.dump({"history": os.path.join(TMP, "codex_hist2", "messages.json"), "label": "Codex",
                   "mcp_servers": [{"name": "delegate", "transport": "stdio", "command": sys.executable,
                                    "args": [os.path.join(ROOT, "python", "mcp_delegate.py"), "--config", dcfg]},
                                   {"name": "sandbox", "transport": "stdio", "command": sys.executable,
                                    "args": [os.path.join(ROOT, "python", "mcp_sandbox.py"), "--workspace",
                                             os.path.join(TMP, "ws"), "--approvals", os.path.join(TMP, "appr")],
                                    "tool_timeout": 1000}]}, f)
    os.makedirs(os.path.join(TMP, "codex_hist2"), exist_ok=True)
    c = Agent(cfg2)
    c.read_until({"ready"})
    ids, urls = [], []
    for _ in range(2):
        c.send({"type": "user", "content": "Please use the tool, then answer."})
        ev = c.read_until({"done"})
        ids += [e["id"] for e in ev if e["type"] == "tool_call"]
        argv = runs()[-1]["argv"]
        configs = [argv[i + 1] for i, x in enumerate(argv) if x == "-c"]
        urls += [x for x in configs if x.startswith("mcp_servers.delegate.url=")]
        sandbox_ok = (any(x.startswith('mcp_servers.sandbox.url="http://127.0.0.1:') for x in configs)
                      and "mcp_servers.sandbox.tool_timeout_sec=1000" in configs
                      and not any(x.startswith("mcp_servers.sandbox.command=") for x in configs))
        check(not any(x.startswith("mcp_servers.delegate.command=") for x in configs),
              "with workers, Codex is given the delegate's address, not a command to start it each message")
    check(len(urls) == 2 and urls[0] == urls[1] and '"http://127.0.0.1:' in urls[0],
          "...the same delegate for every message, on this Mac only")
    check(sandbox_ok, "the code runner too, so a run the user answers after the reply ended still runs")
    check(len(ids) == 2 and ids[0] != ids[1], f"tool calls of different messages have different ids ({ids})")
    c.close()

    # Not signed in: it says so and ends.
    b = Agent(cfg, env={"FAKE_CODEX_LOGGED_OUT": "1"})
    out = b.p.stdout.read()
    b.p.wait(10)
    log = open(os.path.join(TMP, "codex_agent.log")).read()
    check(b.p.returncode != 0 and "ready" not in out and "codex login" in log, "not signed in: it says to run codex login")

    print(f"codex checks: {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
