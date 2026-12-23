#!/usr/bin/env python3
"""A plugin program for the app's plugin host tests (tests/session_driver.cpp): it speaks the
protocol (docs/plugin-protocol.md) by hand, without the aiconsole_plugin library, so that the
host is checked on its own. What it gets is written to its storage (events.jsonl, init.json),
and its run command ("command/run") does what its args say:

    send|draft|note|show TEXT   answer with that outcome
    ask METHOD JSON             make that request of the app; show the answer (or the error)
    sleep SECONDS               answer after that long
    junk                        write a line that isn't JSON-RPC first
    crash                       exit at once, without answering
"""
import json
import os
import sys
import threading
import time

DATA = os.environ.get("AICONSOLE_PLUGIN_DATA", ".")
out_lock = threading.Lock()
waiting: dict[int, dict] = {}
waiting_lock = threading.Condition()
next_id = [1000]


def write(message: dict) -> None:
    with out_lock:
        sys.stdout.write(json.dumps(message) + "\n")
        sys.stdout.flush()


def record(name: str, obj) -> None:
    with open(os.path.join(DATA, name), "a", encoding="utf-8") as f:
        f.write(json.dumps(obj) + "\n")


def ask(method: str, params: dict, timeout: float = 20) -> dict:
    """A request to the app: its whole answer ({"result": ...} or {"error": ...})."""
    with waiting_lock:
        rid = next_id[0]
        next_id[0] += 1
    write({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
    deadline = time.monotonic() + timeout
    with waiting_lock:
        while rid not in waiting and time.monotonic() < deadline:
            waiting_lock.wait(0.1)
        return waiting.pop(rid, {"error": {"code": 0, "message": "no answer"}})


def run_command(args: str) -> dict:
    verb, _, rest = args.partition(" ")
    if verb in ("send", "draft", "note", "show"):
        return {verb: rest}
    if verb == "ask":
        method, _, params = rest.partition(" ")
        answer = ask(method, json.loads(params or "{}"))
        return {"show": json.dumps(answer.get("result") if "result" in answer else {"error": answer["error"]},
                                   sort_keys=True)}
    if verb == "sleep":
        time.sleep(float(rest))
        return {}
    if verb == "junk":
        with out_lock:
            sys.stdout.write("this is not a JSON-RPC message\n")
            sys.stdout.flush()
        return {"show": "junk sent"}
    if verb == "crash":
        os._exit(3)
    return {"show": f"unknown: {args}"}


def answer(message: dict) -> None:
    method, params, rid = message.get("method"), message.get("params") or {}, message.get("id")
    try:
        if method == "initialize":
            with open(os.path.join(DATA, "init.json"), "w", encoding="utf-8") as f:
                json.dump(params, f)
            events = (["made.up"] if params.get("settings", {}).get("bad_events")
                      else ["chat.opened", "chat.message", "chat.turn_done", "chat.tool_call", "file.attached",
                            "run.finished", "app.quitting"])
            result = {"api": "0.2", "events": events}
        elif method == "shutdown":
            write({"jsonrpc": "2.0", "id": rid, "result": None})
            os._exit(0)
        elif method == "panel/open":
            result = {"content": {"type": "column", "children": [
                {"type": "text", "text": f"Hello {params.get('chat')}", "style": "title"},
                {"type": "list", "action": "pick", "items": [{"id": "a", "text": "Alpha"}, {"id": "b", "text": "Beta"}]},
                {"type": "form", "id": "f", "fields": [{"id": "name", "label": "Name", "type": "text", "value": "x"}],
                 "submit": {"text": "Go", "action": "submit"}}]}}
        elif method == "panel/action":
            result = {"content": {"type": "text",
                                  "text": f"picked {params.get('value')} {json.dumps(params.get('form', {}))}"}}
        elif method == "command/run":
            result = run_command(params.get("args", ""))
        elif method == "file-action/run":
            result = {"show": "file " + params.get("file", {}).get("name", "")}
        else:
            write({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": f"no method {method}"}})
            return
        write({"jsonrpc": "2.0", "id": rid, "result": result})
    except Exception as e:  # noqa: BLE001 - a test program: report everything
        write({"jsonrpc": "2.0", "id": rid, "error": {"code": -32603, "message": str(e)}})


for line in sys.stdin:
    try:
        message = json.loads(line)
    except ValueError:
        continue
    if "method" not in message:                        # an answer to one of our requests
        with waiting_lock:
            waiting[message.get("id")] = message
            waiting_lock.notify_all()
    elif "id" in message:
        threading.Thread(target=answer, args=(message,), daemon=True).start()
    elif message["method"] == "event":
        record("events.jsonl", message["params"])
    elif message["method"] == "settings/changed":
        record("settings.jsonl", message["params"])
