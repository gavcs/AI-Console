#!/usr/bin/env python3
"""Checks on python/mcp_delegate.py, driven over stdio as an MCP client would.

    python3 delegate_checks.py <project root> <temp dir>

Starts two tests/fake_model.py servers (one of them answers with text that
contains a worker's API key, to check it is blanked out), writes a delegate
config with workers pointing at them (plus one at a port nobody listens on),
and checks list_workers, delegate + job_result, a job that is still running,
cancelling, the limit on running jobs, a worker that cannot be reached, that
workers get the configured MCP tools, and that the API key is sent to the model
server but appears in no tool result and no log line. Prints one
"ok"/"FAILED" line per check; exit code 1 if any failed.
"""
import asyncio
import json
import os
import socket
import subprocess
import sys
import time

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ROOT, TMP = sys.argv[1], sys.argv[2]
KEY = "sk-delegate-secret-4242"
failures = 0
results: list[str] = []           # every tool result, to look for the key in


def check(ok, what):
    global failures
    print(f"  {'ok' if ok else 'FAILED'}: {what}")
    failures += 0 if ok else 1


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start_model(capture, reply):
    port = free_port()
    proc = subprocess.Popen([sys.executable, os.path.join(ROOT, "tests", "fake_model.py"), str(port), capture, reply])
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", port), 0.2).close()
            break
        except OSError:
            time.sleep(0.1)
    else:
        print(f"  (the fake model server on 127.0.0.1:{port} did not answer; exit code {proc.poll()})")
    return port, proc


async def call(session, tool, **args):
    res = await session.call_tool(tool, args)
    text = "\n".join(c.text for c in res.content if getattr(c, "text", None))
    results.append(text)
    return text


async def until_state(session, job, state, timeout):
    """job_result until it reports `state` (or the time is up); returns the last text."""
    deadline = time.time() + timeout
    text = ""
    while time.time() < deadline:
        text = await call(session, "job_result", job=job, wait_seconds=min(10, int(deadline - time.time()) + 1))
        if f": {state}" in text:
            break
    return text


def job_id(text):
    # "job 3 started on alpha. ..."
    parts = text.split()
    return parts[1] if len(parts) > 1 and parts[0] == "job" else ""


async def run(config, log_path):
    with open(log_path, "w") as log:
        params = StdioServerParameters(command=sys.executable,
                                       args=[os.path.join(ROOT, "python", "mcp_delegate.py"), "--config", config],
                                       # as under Claude Code, which marks what it starts
                                       env={**os.environ, "CLAUDECODE": "1",
                                            "FAKE_CLAUDE_CAPTURE": os.path.join(TMP, "claude_worker_cap.json"),
                                            "FAKE_CODEX_CAPTURE": os.path.join(TMP, "codex_worker_cap.json"),
                                            "CODEX_HOME": os.path.join(TMP, "codex_home")},
                                       cwd=TMP)
        async with stdio_client(params, errlog=log) as (read, write):
            async with ClientSession(read, write) as session:
                await session.initialize()
                tools = {t.name: t for t in (await session.list_tools()).tools}
                check({"list_workers", "delegate", "job_result", "cancel_job"} <= set(tools),
                      "the four tools are offered")
                props = tools["delegate"].inputSchema.get("properties", {})
                check({"task", "worker", "context"} <= set(props), "delegate takes task, worker and context")

                text = await call(session, "list_workers")
                check("alpha" in text and "Alpha worker" in text and "beta" in text and "Beta worker" in text,
                      "list_workers lists the workers with their labels")
                check("tools of this session's MCP servers: files" in text,
                      "and says which tools the workers have")
                check("Suited to: fast and light" in text and "Match each task to a worker" in text
                      and "sub-agents" in text,
                      "and what each is suited to, which may use sub-agents, and to match tasks to workers")

                # a quick job, with context
                started = time.time()
                text = await call(session, "delegate", task="What is six times seven?", worker="alpha",
                                  context="We are doing arithmetic.")
                job = job_id(text)
                check(job and "alpha" in text and time.time() - started < 5, "delegate returns at once with a job id")
                text = await call(session, "job_result", job=job, wait_seconds=30)
                check(": done" in text and "worker answer: 42" in text, "job_result returns the worker's answer")
                again = await call(session, "job_result", job=f"job {job}", wait_seconds=0)
                check(again == text, "the result stays available after it was read (and 'job N' is understood)")

                body = json.load(open(os.path.join(TMP, "delegate_cap_a.json")))
                msgs = body["messages"]
                check(msgs[0]["role"] == "system" and "worker" in msgs[0]["content"]
                      and "Extra worker instructions." in msgs[0]["content"],
                      "the worker gets a worker system prompt, with the configured extra")
                check("You are the model alpha-model." in msgs[0]["content"], "and is told which model it is")
                user = msgs[-1]["content"] if isinstance(msgs[-1]["content"], str) else json.dumps(msgs[-1]["content"])
                check(msgs[-1]["role"] == "user" and "We are doing arithmetic." in user
                      and "What is six times seven?" in user and len(msgs) == 2,
                      "the worker starts fresh, with the context and the task")
                check(body["model"] == "alpha-model", "the worker's model is asked")
                names = [t["function"]["name"] for t in body.get("tools", [])]
                check("files__read_file" in names, "the worker can use the configured MCP tools")
                headers = {k.lower(): v for k, v in json.load(open(os.path.join(TMP, "delegate_cap_a.json.headers"))).items()}
                check(headers.get("authorization") == f"Bearer {KEY}", "the worker's API key is sent to its model server")

                # a reply containing the key is blanked out
                text = await call(session, "delegate", task="say something", worker="beta")
                text = await call(session, "job_result", job=job_id(text), wait_seconds=30)
                check(": done" in text and "***" in text and KEY not in text,
                      "an API key in a worker's answer is blanked out")

                # a Claude Code worker: one `claude -p` run per task
                text = await call(session, "delegate", task="Say hi to the coordinator.", worker="claude-haiku-5-5",
                                  context="A test.")
                text = await call(session, "job_result", job=job_id(text), wait_seconds=30)
                check(": done" in text and "claude worker answer: Say hi to the coordinator." in text,
                      "a Claude Code worker runs the task and returns its answer")
                cap = json.load(open(os.path.join(TMP, "claude_worker_cap.json")))
                argv = cap["argv"]
                check(argv[argv.index("--model") + 1] == "claude-haiku-5-5" and "--no-session-persistence" in argv
                      and argv[argv.index("--effort") + 1] == "low" and argv[argv.index("--tools") + 1] == "Task",
                      "with its model and effort, only Claude Code's sub-agents (it may use them), nothing saved")
                mcp = json.load(open(argv[argv.index("--mcp-config") + 1])) if os.path.exists(
                    argv[argv.index("--mcp-config") + 1]) else None
                allowed = argv[argv.index("--allowedTools") + 1] if "--allowedTools" in argv else ""
                check("mcp__files" in allowed and "Task" in allowed and "delegate" not in allowed,
                      "it gets the session's MCP servers, and not the delegate server (no handing tasks on)")
                check("You are the model claude-haiku-5-5." in argv[argv.index("--append-system-prompt") + 1]
                      and "Context:\nA test." in cap["stdin"], "it is told what it is, and given the context")
                del mcp
                jid = job_id(await call(session, "delegate", task="Look around.", worker="claude-haiku-5-5",
                                        context="Some context."))
                await call(session, "job_result", job=jid, wait_seconds=30)
                details = json.load(open(os.path.join(TMP, "jobs", f"{jid}.json")))
                steps = [(s["kind"], s["text"]) for s in details["progress"]]
                check(details["task"] == "Look around." and details["context"] == "Some context."
                      and ("text", "Looking it up.") in steps and ("result", "a.txt") in steps
                      and any(k == "tool" and v.startswith("mcp__files__list_dir  path: .") for k, v in steps)
                      and details["state"] == "done" and "claude worker answer" in details["answer"],
                      "a job's details file has its task, context, each step (text, tool call, result) and answer")
                status = json.load(open(os.path.join(TMP, "delegate_jobs.json")))
                check(status["pid"] > 0 and status["details_dir"] == os.path.join(TMP, "jobs")
                      and status["control_file"] == os.path.join(TMP, "control.json"),
                      "the status file says where the details are, where to ask for a stop, and its process")
                jid = job_id(await call(session, "delegate", task="A slow worker task.", worker="claude-haiku-5-5"))
                await until_state(session, jid, "running", 10)
                for _ in range(50):              # until it has started its steps
                    if os.path.exists(os.path.join(TMP, "jobs", f"{jid}.json")) and json.load(
                            open(os.path.join(TMP, "jobs", f"{jid}.json")))["progress"]:
                        break
                    await asyncio.sleep(0.1)
                t0 = time.time()
                json.dump({"cancel": [int(jid)]}, open(os.path.join(TMP, "control.json"), "w"))
                text = await until_state(session, jid, "stopped by the user", 10)
                details = json.load(open(os.path.join(TMP, "jobs", f"{jid}.json")))
                check("stopped by the user" in text and time.time() - t0 < 8 and details["state"] == "cancelled"
                      and details["stopped_by_user"] and not os.path.exists(os.path.join(TMP, "control.json")),
                      "Stop in the app (control.json) stops a running job, and the model is told the user stopped it")

                # a Codex worker: one `codex exec` run per task, not kept in Codex's history
                text = await call(session, "job_result", wait_seconds=30, job=job_id(
                    await call(session, "delegate", task="Say hi.", worker="gpt-6-luna", effort="max")))
                cx = json.load(open(os.path.join(TMP, "codex_worker_cap.json")))[-1]
                configs = [cx["argv"][i + 1] for i, x in enumerate(cx["argv"]) if x == "-c"]
                check(": done" in text and "codex says: Say hi." in text, "a Codex worker runs the task and answers")
                check("--ephemeral" in cx["argv"] and "--subagents" in cx["argv"]
                      and cx["argv"][cx["argv"].index("-m") + 1] == "gpt-6-luna" and 'model_reasoning_effort="max"' in configs
                      and any(c.startswith("mcp_servers.files.command=") for c in configs)
                      and not any(c.startswith("mcp_servers.delegate") for c in configs),
                      "...as codex exec, not saved, with its sub-agents, model, effort and the session's MCP servers")

                # effort, chosen per task by the main model
                text = await call(session, "job_result", wait_seconds=30, job=job_id(
                    await call(session, "delegate", task="What is six times seven?", worker="alpha", effort="off")))
                body = json.load(open(os.path.join(TMP, "delegate_cap_a.json")))
                check(": done" in text and "effort off" in text and body.get("reasoning_effort") == "none"
                      and body.get("chat_template_kwargs", {}).get("enable_thinking") is False,
                      "effort off: the model server is asked for no reasoning, and the result says so")
                await call(session, "job_result", wait_seconds=30, job=job_id(
                    await call(session, "delegate", task="What is six times seven?", worker="alpha", effort="high")))
                body = json.load(open(os.path.join(TMP, "delegate_cap_a.json")))
                check(body.get("reasoning_effort") == "high"
                      and body.get("chat_template_kwargs", {}).get("enable_thinking") is True,
                      "effort high: asked for reasoning")
                await call(session, "job_result", wait_seconds=30, job=job_id(
                    await call(session, "delegate", task="Think hard.", worker="claude-haiku-5-5", effort="max")))
                argv = json.load(open(os.path.join(TMP, "claude_worker_cap.json")))["argv"]
                check(argv[argv.index("--effort") + 1] == "max", "a Claude Code worker runs with the effort asked for")
                await call(session, "job_result", wait_seconds=30, job=job_id(
                    await call(session, "delegate", task="Quick one.", worker="claude-haiku-5-5", effort="off")))
                argv = json.load(open(os.path.join(TMP, "claude_worker_cap.json")))["argv"]
                check(argv[argv.index("--effort") + 1] == "low", "...and \"off\" is its lowest level")
                text = await call(session, "delegate", task="x", worker="alpha", effort="hyper")
                check(text.startswith("ERROR") and "off, low, medium, high, max" in text,
                      "an unknown effort gives an error listing the levels")
                text = await call(session, "list_workers")
                check("Effort: off (no reasoning, fastest) to high" in text and "Choose how hard" in text,
                      "list_workers says what effort each worker takes, and to choose it per task")

                # errors
                text = await call(session, "delegate", task="anything", worker="nobody")
                check(text.startswith("ERROR") and "alpha" in text, "an unknown worker gives an error naming the workers")
                text = await call(session, "job_result", job="999", wait_seconds=0)
                check(text.startswith("ERROR"), "an unknown job gives an error")
                text = await call(session, "delegate", task="anything", worker="gamma")
                text = await call(session, "job_result", job=job_id(text), wait_seconds=30)
                check(": failed" in text and len(text) < 600, "a worker that cannot be reached fails, briefly")
                check("not running" in text and "Start server" in text,
                      "and says its model server is not running, and where to start it")

                # a job that takes a while: running, then done
                text = await call(session, "delegate", task="a slow one please", worker="alpha")
                slow = job_id(text)
                started = time.time()
                text = await call(session, "job_result", job=slow, wait_seconds=1)
                check(": running" in text and time.time() - started < 4, "job_result on a running job says running")
                text = await call(session, "job_result", job=slow, wait_seconds=500)   # clamped to 120
                check(": done" in text and "word0 word1" in text and "word99" in text,
                      "...and later done, with the whole answer")

                # cancelling, and the limit on running jobs (max_jobs is 2)
                one = job_id(await call(session, "delegate", task="slow job one", worker="alpha"))
                two = job_id(await call(session, "delegate", task="slow job two", worker="beta"))
                text = await call(session, "delegate", task="one too many", worker="alpha")
                third = job_id(text)
                check("queued" in text and third, "a job past the limit is queued, not refused")
                text = await call(session, "job_result", job=third, wait_seconds=0)
                check(": queued" in text, "job_result says it is waiting for a free slot")
                await asyncio.sleep(0.5)
                started = time.time()
                text = await call(session, "cancel_job", job=one)
                if ": cancelled" not in text:
                    text = await until_state(session, one, "cancelled", 5)
                check(": cancelled" in text and time.time() - started < 5, "cancel_job cancels a running job")
                text = await call(session, "job_result", job=one, wait_seconds=0)
                check(": cancelled" in text, "a cancelled job stays cancelled")
                text = await call(session, "cancel_job", job=one)
                check("not running" in text, "cancelling a finished job says so")
                text = await call(session, "job_result", job=third, wait_seconds=10)
                check(": done" in text, "the queued job starts by itself when a slot frees up, and runs")
                await call(session, "cancel_job", job=two)
                await call(session, "cancel_job", job=third)

                # next_result: whichever job finishes first, each once
                while "every finished job" not in await call(session, "next_result", wait_seconds=0):
                    pass                                  # (drain what earlier checks left unreported)
                slow2 = job_id(await call(session, "delegate", task="a slow one please", worker="alpha"))
                quick = job_id(await call(session, "delegate", task="What is six times seven?", worker="beta"))
                text = await call(session, "next_result", wait_seconds=60)
                check(f"job {quick} " in text and ": done" in text and "still running" in text,
                      "next_result gives the job that finishes first, and says how many are still out")
                text = await call(session, "next_result", wait_seconds=60)
                check(f"job {slow2} " in text and ": done" in text, "...and the next call the one after it")
                text = await call(session, "next_result", wait_seconds=0)
                check("every finished job has been reported" in text, "...and then that nothing is left")

                # a worker that answers with nothing fails (after one more try), not "done"
                text = await call(session, "job_result", wait_seconds=30,
                                  job=job_id(await call(session, "delegate", task="anything", worker="delta")))
                check(": failed" in text and "nothing, twice" in text, "an empty answer is a failure, said so")

                # a long answer: cut off, with how to read the rest, and readable in parts
                long = job_id(await call(session, "delegate", task="say a lot", worker="epsilon"))
                text = await call(session, "job_result", job=long, wait_seconds=30)
                check(": done" in text and "5000 more chars" in text and f'offset=20000' in text,
                      "a long answer is cut off with how to get the rest")
                text = await call(session, "job_result", job=long, offset=20000)
                check(text.count("y") >= 5000 and "[end of the answer]" in text, "...and the rest comes with offset")

                # a worker of its own limit (a local server: one job at a time)
                while "every finished job" not in await call(session, "next_result", wait_seconds=0):
                    pass
                first = job_id(await call(session, "delegate", task="a slow one please", worker="epsilon"))
                text = await call(session, "delegate", task="then a quick one", worker="epsilon")
                second = job_id(text)
                check("queued" in text and "takes 1 job(s) at a time" in text,
                      "a second job for a one-at-a-time worker waits its turn, and says why")
                text = await call(session, "delegate", task="What is six times seven?", worker="alpha")
                check("started" in text, "a job waiting for its worker's turn takes no shared slot: another "
                                         "worker's job starts (max_jobs is 2)")
                await call(session, "job_result", job=job_id(text), wait_seconds=10)
                text = await call(session, "list_workers")
                check("Takes 1 job at a time" in text, "list_workers says that worker takes one job at a time")
                await asyncio.sleep(1.2)
                await call(session, "cancel_job", job=first)
                text = await call(session, "job_result", job=second, wait_seconds=10)
                check(": done" in text and "in the queue" in text,
                      "when the first is done the second runs, and its time says how long it waited")

                # the status file the app shows: workers and jobs, kept up to date
                status = json.load(open(os.path.join(TMP, "delegate_jobs.json")))
                states = {j["id"]: j["state"] for j in status["jobs"]}
                names = [w["name"] for w in status["workers"]]
                check("alpha" in names and "epsilon" in names and status["max_jobs"] == 2,
                      "the status file lists the workers")
                check(len(states) >= 10 and {"done", "failed", "cancelled"} <= set(states.values())
                      and all(j["finished_at"] >= j["started_at"] for j in status["jobs"] if j["finished_at"]),
                      "...and every job, with its state and times")
                live = job_id(await call(session, "delegate", task="a slow one please", worker="alpha"))
                await asyncio.sleep(0.5)
                status = json.load(open(os.path.join(TMP, "delegate_jobs.json")))
                check(any(str(j["id"]) == live and j["state"] == "running" and j["started_at"] > 0
                          for j in status["jobs"]), "a running job shows as running, as it runs")
                await call(session, "cancel_job", job=live)
                status_text = open(os.path.join(TMP, "delegate_jobs.json")).read()
                check(KEY not in status_text, "the API key is not in the status file")

    check(not any(KEY in r for r in results), "the API key appears in no tool result")
    check(KEY not in open(log_path).read(), "the API key appears in no log line")


async def http_checks(config_path):
    """--http: the server outlives a client, and so do its jobs (a Codex chat connects once per message)."""
    from mcp.client.streamable_http import streamablehttp_client
    port = free_port()
    proc = subprocess.Popen([sys.executable, os.path.join(ROOT, "python", "mcp_delegate.py"), "--config", config_path,
                             "--http", str(port), "--path", "/secret-path/mcp"], stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), 0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        url = f"http://127.0.0.1:{port}/secret-path/mcp"
        async with streamablehttp_client(url) as (r, w, _), ClientSession(r, w) as s:
            await s.initialize()
            first = await call(s, "delegate", task="A slow worker task.", worker="claude-haiku-5-5")
        async with streamablehttp_client(url) as (r, w, _), ClientSession(r, w) as s:   # the next message
            await s.initialize()
            second = await call(s, "delegate", task="Say hi.", worker="claude-haiku-5-5")
            still = await call(s, "job_result", job=job_id(first), wait_seconds=1)
            await call(s, "cancel_job", job=job_id(first))
        check(job_id(first) != job_id(second) and ": running" in still,
              "over HTTP, a job outlives the client that started it, and job numbers go on")
    finally:
        proc.terminate()
        proc.wait(timeout=10)
    status = json.load(open(os.path.join(TMP, "delegate_jobs.json")))
    check(all(j["state"] not in ("running", "queued") for j in status["jobs"]),
          "when the server ends, no job is left marked running")


def main():
    cap_a, cap_b = os.path.join(TMP, "delegate_cap_a.json"), os.path.join(TMP, "delegate_cap_b.json")
    port_a, model_a = start_model(cap_a, "worker answer: 42")
    port_b, model_b = start_model(cap_b, f"the key is {KEY}, oops")
    port_d, model_d = start_model(os.path.join(TMP, "delegate_cap_d.json"), "")            # answers nothing
    port_e, model_e = start_model(os.path.join(TMP, "delegate_cap_e.json"), "y" * 25000)   # a long answer
    extra = [model_d, model_e]
    try:
        config = os.path.join(TMP, "delegate.json")
        with open(config, "w") as f:
            json.dump({
                "workers": [
                    {"name": "alpha", "label": "Alpha worker", "base_url": f"http://127.0.0.1:{port_a}/v1",
                     "api_key": KEY, "model": "alpha-model", "effort": ""},
                    {"name": "beta", "label": "Beta worker", "base_url": f"http://127.0.0.1:{port_b}/v1",
                     "api_key": "", "model": "beta-model"},
                    {"name": "gamma", "label": "Nobody home", "base_url": f"http://127.0.0.1:{free_port()}/v1",
                     "model": "gamma-model"},
                    {"name": "delta", "label": "Says nothing", "base_url": f"http://127.0.0.1:{port_d}/v1",
                     "model": "delta-model"},
                    {"name": "epsilon", "label": "One at a time", "base_url": f"http://127.0.0.1:{port_e}/v1",
                     "model": "epsilon-model", "max_parallel": 1},
                    {"name": "gpt-6-luna", "label": "OpenAI Codex · GPT-6-Luna", "kind": "codex",
                     "codex": os.path.join(ROOT, "tests", "fake_codex.py"), "model": "gpt-6-luna", "subagents": True},
                    {"name": "claude-haiku-5-5", "label": "Claude Code · Haiku 5.5", "kind": "claude-code",
                     "claude": os.path.join(ROOT, "tests", "fake_claude.py"), "model": "claude-haiku-5-5",
                     "effort": "low", "subagents": True, "hint": "fast and light: simple, well-defined tasks"},
                ],
                "mcp_servers": [{"name": "files", "transport": "stdio", "command": sys.executable,
                                 "args": [os.path.join(ROOT, "python", "mcp_files.py"), "--root", TMP]}],
                "max_jobs": 2,
                "status_file": os.path.join(TMP, "delegate_jobs.json"),
                "system": "Extra worker instructions.",
            }, f)
        print("delegate")
        asyncio.run(asyncio.wait_for(run(config, os.path.join(TMP, "delegate.log")), 120))
        print("delegate over HTTP")
        asyncio.run(asyncio.wait_for(http_checks(config), 60))
    except Exception as e:  # noqa: BLE001 - one failure, with the reason
        check(False, f"the run went through ({type(e).__name__}: {e})")
        try:
            print("  log: " + open(os.path.join(TMP, "delegate.log")).read()[-1500:])
        except OSError:
            pass
    finally:
        model_a.kill()
        model_b.kill()
        for m in extra:
            m.kill()
    print(f"delegate checks: {failures} failure(s)")
    sys.exit(1 if failures else 0)


main()
