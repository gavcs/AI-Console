"""A program that speaks the protocol by hand, for tests/sdk_checks.py (no library).

RAW_API and RAW_EVENTS (comma-separated) set what it answers `initialize` with.
Methods: `junk` writes lines that aren't messages before its answer; `overlong`
writes a line longer than 8 MB; `ask-app` sends the app a request it doesn't know
and answers with what came back.
"""
import json
import os
import sys

out = sys.stdout.buffer
print("this line is not a message", flush=True)


def send(message: dict) -> None:
    out.write(json.dumps(message).encode() + b"\n")
    out.flush()


for line in sys.stdin.buffer:
    message = json.loads(line)
    method, request_id = message.get("method"), message.get("id")
    if method == "initialize":
        events = [e for e in os.environ.get("RAW_EVENTS", "").split(",") if e]
        send({"jsonrpc": "2.0", "id": request_id, "result": {"api": os.environ.get("RAW_API", "0.2"), "events": events}})
    elif method == "junk":
        out.write(b"not json at all\n")
        out.write(b'{"just": "an object"}\n')
        out.write(b'{"jsonrpc": "2.0", "id": 999999, "result": "an answer to nothing"}\n')
        send({"jsonrpc": "2.0", "id": request_id, "result": "after the junk"})
    elif method == "overlong":
        out.write(b'"' + b"x" * (9 << 20) + b'"\n')
        out.flush()
    elif method == "ask-app":
        send({"jsonrpc": "2.0", "id": "raw-1", "method": "frobnicate", "params": {}})
        answer = json.loads(sys.stdin.buffer.readline())
        send({"jsonrpc": "2.0", "id": request_id, "result": answer})
    elif method == "shutdown":
        send({"jsonrpc": "2.0", "id": request_id, "result": None})
    elif request_id is not None:
        send({"jsonrpc": "2.0", "id": request_id, "error": {"code": -32601, "message": f"unknown method {method}"}})
