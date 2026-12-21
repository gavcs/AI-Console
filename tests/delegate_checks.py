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
                                       env=dict(os.environ), cwd=TMP)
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

                # errors
                text = await call(session, "delegate", task="anything", worker="nobody")
                check(text.startswith("ERROR") and "alpha" in text, "an unknown worker gives an error naming the workers")
                text = await call(session, "job_result", job="999", wait_seconds=0)
                check(text.startswith("ERROR"), "an unknown job gives an error")
                text = await call(session, "delegate", task="anything", worker="gamma")
                text = await call(session, "job_result", job=job_id(text), wait_seconds=30)
                check(": failed" in text and len(text) < 600, "a worker that cannot be reached fails, briefly")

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
                check(text.startswith("ERROR") and "2 jobs" in text, "too many running jobs gives an error")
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
                text = await call(session, "delegate", task="room again", worker="alpha")
                check(job_id(text) != "", "after a cancel there is room for another job")
                await call(session, "cancel_job", job=two)
                await call(session, "cancel_job", job=job_id(text))

    check(not any(KEY in r for r in results), "the API key appears in no tool result")
    check(KEY not in open(log_path).read(), "the API key appears in no log line")


def main():
    cap_a, cap_b = os.path.join(TMP, "delegate_cap_a.json"), os.path.join(TMP, "delegate_cap_b.json")
    port_a, model_a = start_model(cap_a, "worker answer: 42")
    port_b, model_b = start_model(cap_b, f"the key is {KEY}, oops")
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
                ],
                "mcp_servers": [{"name": "files", "transport": "stdio", "command": sys.executable,
                                 "args": [os.path.join(ROOT, "python", "mcp_files.py"), "--root", TMP]}],
                "max_jobs": 2,
                "system": "Extra worker instructions.",
            }, f)
        print("delegate")
        asyncio.run(asyncio.wait_for(run(config, os.path.join(TMP, "delegate.log")), 90))
    except Exception as e:  # noqa: BLE001 - one failure, with the reason
        check(False, f"the run went through ({type(e).__name__}: {e})")
        try:
            print("  log: " + open(os.path.join(TMP, "delegate.log")).read()[-1500:])
        except OSError:
            pass
    finally:
        model_a.kill()
        model_b.kill()
    print(f"delegate checks: {failures} failure(s)")
    sys.exit(1 if failures else 0)


main()
