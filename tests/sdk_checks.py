#!/usr/bin/env python3
"""Checks on the plugins' Python library: sdk/python (aiconsole_plugin).

    python3 sdk_checks.py <project root> <temp dir>

The widget builders and outcomes; manifest checking (what the app takes, skips
and refuses); the protocol as bytes on the wire (framing, errors, the 8 MB
limit, nothing but messages on stdout); the handshake both ways; requests
answered concurrently; the plugin's calls to the app, answered, refused and
timed out; the program started exactly as the app starts it (its command,
environment, folder and log) and stopped as the app stops it; the program
dying with requests waiting; the backend probes, which seatbelt-box must pass
and leaky-box must fail, with the folder they make in your home folder always
removed; and `python3 -m aiconsole_plugin check`. Prints one "ok"/"FAILED"
line per check; exit code 1 if any failed.
"""
import base64
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT, TMP = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
SDK = ROOT / "sdk" / "python"
sys.path.insert(0, str(SDK))

from aiconsole_plugin import (CallTimeout, Disconnected, PluginError, RpcError, manifest, outcome,  # noqa: E402
                              spec, ui)
from aiconsole_plugin.client import (HandshakeError, PluginStartError, ProgramClient,  # noqa: E402
                                     program_environment, resolve_command)
from aiconsole_plugin.harness import FakeApp, PluginHarness  # noqa: E402
from aiconsole_plugin.probes import NAMES, probe_plugin, run_probes  # noqa: E402

PLUGINS = ROOT / "tests" / "plugins"
EVERYTHING, RAW, LEAKY = PLUGINS / "everything", PLUGINS / "raw", PLUGINS / "leaky-box"
HELLO, SEATBELT = ROOT / "sdk" / "examples" / "hello", ROOT / "sdk" / "examples" / "seatbelt-box"

failures = 0
checks = 0


def check(ok, what):
    global failures, checks
    checks += 1
    print(f"  {'ok' if ok else 'FAILED'}: {what}", flush=True)
    failures += 0 if ok else 1


def raises(fn, kind, code=None):
    """Whether fn() raises `kind` (with `code`, for an RpcError)."""
    try:
        fn()
    except kind as e:
        return code is None or getattr(e, "code", None) == code
    except Exception:
        return False
    return False


TMP.mkdir(parents=True, exist_ok=True)
_dirs = 0


def fresh(name: str) -> Path:
    """A new folder under the temp dir."""
    global _dirs
    _dirs += 1
    path = TMP / f"{_dirs:02d}-{name}"
    shutil.rmtree(path, ignore_errors=True)
    path.mkdir(parents=True)
    return path


def canaries() -> set[str]:
    return {p.name for p in Path.home().iterdir() if p.name.startswith(".aiconsole-probe-")}


CANARIES_BEFORE = canaries()


# ---- widgets and outcomes ------------------------------------------------------------------------

def widget_checks():
    check(ui.column(ui.text("a"), None, [ui.separator(), ui.row()]) ==
          {"type": "column", "children": [{"type": "text", "text": "a"}, {"type": "separator"},
                                          {"type": "row", "children": []}]},
          "column/row: children given one by one or in lists, None left out")
    check(ui.text("T", style="title") == {"type": "text", "text": "T", "style": "title"} and
          raises(lambda: ui.text("x", style="huge"), ValueError), "text: its styles, and others refused")
    check(ui.link("Docs", "https://example.com") == {"type": "link", "text": "Docs", "url": "https://example.com"} and
          raises(lambda: ui.link("x", "http://example.com"), ValueError), "link: https only")
    check(ui.code("int x;", language="c", title="f") ==
          {"type": "code", "text": "int x;", "language": "c", "title": "f"} and ui.code("x") == {"type": "code", "text": "x"},
          "code: language and title only when given")
    check(ui.hex(b"\x7fELF", offset=16) == {"type": "hex", "base64": base64.b64encode(b"\x7fELF").decode(), "offset": 16}
          and raises(lambda: ui.hex(b"\0" * (64 * 1024 + 1)), ValueError), "hex: base64 and offset, at most 64 KB")
    check(ui.list([ui.item("a", "A", detail="d")], action="open", selected="a") ==
          {"type": "list", "items": [{"id": "a", "text": "A", "detail": "d"}], "action": "open", "selected": "a"},
          "list: items with detail, action, selected")
    check(ui.table(["Name", "Size"], [("r1", ["a", 1]), ui.table_row("r2", ["b", None])], action="row") ==
          {"type": "table", "columns": ["Name", "Size"], "action": "row",
           "rows": [{"id": "r1", "cells": ["a", "1"]}, {"id": "r2", "cells": ["b", ""]}]},
          "table: columns, rows (pairs or table_row), cells as text")
    check(ui.tree([ui.item("1", "root", children=[ui.item("2", "leaf")])], action="t") ==
          {"type": "tree", "items": [{"id": "1", "text": "root", "children": [{"id": "2", "text": "leaf"}]}], "action": "t"},
          "tree: nested items")
    check(ui.button("Go", action="go", value={"n": 1}) == {"type": "button", "text": "Go", "action": "go", "value": {"n": 1}}
          and ui.button("Go", "go") == {"type": "button", "text": "Go", "action": "go"}, "button: action and value")
    f = ui.form("f", [ui.field("n", "Name", value="x"), ui.field("m", "Mode", "choice", choices=["a", "b"], default="a"),
                      ui.field("k", "Count", "number", min=1, max=9)], "Save", "save")
    check(f == {"type": "form", "id": "f", "submit": {"text": "Save", "action": "save"},
                "fields": [{"id": "n", "label": "Name", "type": "text", "value": "x"},
                           {"id": "m", "label": "Mode", "type": "choice", "default": "a", "choices": ["a", "b"]},
                           {"id": "k", "label": "Count", "type": "number", "min": 1, "max": 9}]},
          "form: fields and submit")
    check(raises(lambda: ui.field("x", "X", "slider"), ValueError) and raises(lambda: ui.field("x", "X", "choice"), ValueError),
          "field: unknown types and a choice without choices refused")
    check(ui.separator() == {"type": "separator"}, "separator")
    everything = ui.column(ui.text("t"), ui.link("l", "https://x.org"), ui.code("c"), ui.hex(b"ab"), ui.list([]),
                           ui.table(["a"], [("1", ["x"])]), ui.tree([]), ui.button("b", "a"), f, ui.separator(), ui.row())
    check(ui.validate(everything) == [] and ui.count(everything) == 12, "validate: a panel using every widget is fine")
    bad = ui.validate({"type": "column", "children": [{"type": "gauge"}, {"type": "table", "columns": ["a"], "rows": [
        {"id": "1", "cells": ["x", "y"]}]}, {"type": "link", "text": "x", "url": "http://x"}, {"text": "no type"}]})
    check(len(bad) == 4 and "unknown widget type" in bad[0] and "2 cells for 1 columns" in bad[1],
          "validate: unknown types, wrong cells, http links and typeless widgets found")
    check("5001 widgets" in ui.too_large(ui.column([ui.text("x")] * 5000)) and
          "bytes" in ui.too_large(ui.code("x" * (2 << 20))) and ui.too_large(ui.text("x")) == "",
          "too_large: over 5000 widgets or 2 MB")


def outcome_checks():
    check([outcome.send("a"), outcome.draft("b"), outcome.note("c"), outcome.show("d"), outcome.nothing()] ==
          [{"send": "a"}, {"draft": "b"}, {"note": "c"}, {"show": "d"}, {}], "outcomes: send, draft, note, show, nothing")
    check(outcome.check(None) == {} and outcome.check({"show": "x"}) == {"show": "x"} and
          raises(lambda: outcome.check({"show": "x", "send": "y"}), ValueError) and
          raises(lambda: outcome.check({"shout": "x"}), ValueError) and raises(lambda: outcome.check("x"), ValueError) and
          raises(lambda: outcome.send(3), TypeError), "outcome.check: one key with text, or nothing")


# ---- manifests -------------------------------------------------------------------------------------

GOOD = {"manifest": 1, "id": "owner.plugin", "name": "P", "version": "1.2.3", "description": "D", "author": "A",
        "license": "MIT", "source": "https://example.com/p", "api": "0.2",
        "program": {"command": "python3", "args": ["${PLUGIN_DIR}/main.py"]},
        "contributes": [{"kind": "panel", "version": 1, "id": "p", "title": "P"}]}


def variant(**changes):
    m = json.loads(json.dumps(GOOD))
    for key, value in changes.items():
        if value is None:
            m.pop(key, None)
        else:
            m[key] = value
    return m


def with_contribution(*contributions, **changes):
    return variant(contributes=list(contributions), **changes)


def manifest_checks():
    for folder in (HELLO, SEATBELT, LEAKY, EVERYTHING, RAW):
        r = manifest.check_folder(folder)
        check(r.ok and not r.skipped, f"manifest: {folder.name} is taken whole ({len(r.contributions)} contributions)")
    check(manifest.check(GOOD).ok, "manifest: a minimal good one")
    refused = [
        ("not JSON", b"{nope"),
        ("format 2", variant(manifest=2)),
        ("an id that isn't owner.name", variant(id="Plugin")),
        ("no license", variant(license=None)),
        ("a version that isn't semver", variant(version="1.2")),
        ("an http source", variant(source="http://example.com")),
        ("plugin API 0.3", variant(api="0.3")),
        ("no contributions", variant(contributes=[])),
        ("two contributions with one kind and id", with_contribution(GOOD["contributes"][0], GOOD["contributes"][0])),
        ("two settings", with_contribution(
            {"kind": "settings", "id": "a", "fields": [{"id": "x", "label": "X"}]},
            {"kind": "settings", "id": "b", "fields": [{"id": "y", "label": "Y"}]})),
        ("a contribution without an id", with_contribution({"kind": "panel", "title": "P"})),
        ("a required one it can't take", with_contribution({"kind": "provider", "id": "p", "required": True})),
        ("a program without a command", variant(program={"args": []})),
        ("a needed app version", variant(app=">=9.0.0")),
    ]
    for what, m in refused:
        r = manifest.check(m, app_version="0.1.0")
        check(not r.ok, f"manifest: refused: {what} ({(r.errors or ['accepted!'])[0][:70]})")
    skipped = [
        ("an unknown kind", {"kind": "gadget", "id": "g"}, "doesn't know"),
        ("a newer version of a kind", {"kind": "panel", "version": 2, "id": "q", "title": "Q"}, "v2"),
        ("a reserved kind", {"kind": "provider", "id": "p"}, "isn't supported"),
        ("a command with a prompt and run", {"kind": "command", "id": "c", "title": "C", "prompt": "x", "run": True}, "not both"),
        ("a command with neither", {"kind": "command", "id": "c", "title": "C"}, "prompt or"),
        ("a command with a bad slash", {"kind": "command", "id": "c", "title": "C", "prompt": "x", "slash": "Bad"}, "slash"),
        ("a file action without a match", {"kind": "file-action", "id": "f", "title": "F", "prompt": "x"}, "match"),
        ("a file action with bad magic", {"kind": "file-action", "id": "f", "title": "F", "prompt": "x",
                                          "match": {"magic": ["7F45"]}}, "hex"),
        ("a card with an unknown show", {"kind": "card", "id": "c", "tool": "s__t", "show": "html"}, "show"),
        ("a chat preset without a title", {"kind": "chat-preset", "id": "p"}, "title"),
        ("a choice default not among its choices", {"kind": "settings", "id": "s", "fields": [
            {"id": "m", "label": "M", "type": "choice", "choices": ["a"], "default": "b"}]}, "choices"),
        ("a number field with min above max", {"kind": "settings", "id": "s", "fields": [
            {"id": "n", "label": "N", "type": "number", "min": 5, "max": 1}]}, "min"),
        ("a backend called docker", {"kind": "sandbox-backend", "id": "docker", "title": "D", "isolation": "vm",
                                     "languages": ["python"]}, "app's own"),
        ("a backend with an unknown isolation", {"kind": "sandbox-backend", "id": "b", "title": "B",
                                                 "isolation": "hope", "languages": ["sh"]}, "isolation"),
        ("a non-Linux backend without languages", {"kind": "sandbox-backend", "id": "b", "title": "B",
                                                   "isolation": "process"}, "languages"),
    ]
    for what, c, said in skipped:
        r = manifest.check(with_contribution(GOOD["contributes"][0], c))
        check(r.ok and len(r.skipped) == 1 and said in r.skipped[0], f"manifest: skipped, the rest kept: {what}")
    no_program = with_contribution({"kind": "panel", "id": "p", "title": "P"},
                                   {"kind": "command", "id": "r", "title": "R", "run": True},
                                   {"kind": "command", "id": "ok", "title": "OK", "prompt": "hi"}, program=None)
    r = manifest.check(no_program)
    check(r.ok and len(r.skipped) == 2 and [c["id"] for c in r.contributions] == ["ok"],
          "manifest: panels and run commands need a program")
    r = manifest.check(with_contribution({"kind": "command", "id": "c", "title": "C", "prompt": "x"},
                                         {"kind": "tool-server", "id": "t", "server": {"command": "x"}}, api="0.1",
                                         program=None))
    check(r.ok and [c["kind"] for c in r.contributions] == ["tool-server"] and "API 0.2" in r.skipped[0],
          "manifest: API 0.1 takes the 0.1 kinds and skips the new ones")
    r = manifest.check(with_contribution({"kind": "command", "id": "c", "title": "T" * 70, "prompt": "x"},
                                         permissions=[{"kind": "telepathy"}]))
    check(r.ok and any("cut to 60" in w for w in r.warnings) and any("telepathy" in w for w in r.warnings),
          "manifest: long titles and unknown permissions are warnings")
    plugin = fresh("manifest-program")
    (plugin / "run.sh").write_text("#!/bin/sh\n")
    for what, command, ok in [("a script in the folder", "run.sh", False), ("one outside it", "../x.sh", False),
                              ("one that isn't there", "gone.sh", False)]:
        r = manifest.check(variant(program={"command": command}), folder=plugin)
        check(not r.ok, f"manifest: its program: refused: {what} ({r.errors[0][:60]})")
    (plugin / "run.sh").chmod(0o755)
    check(manifest.check(variant(program={"command": "run.sh"}), folder=plugin).ok,
          "manifest: its program: an executable script in its folder")
    check(manifest.compare_versions("0.10.0", "0.9.1") == 1 and manifest.compare_versions("1.0.0-beta", "1.0.0") == 0,
          "manifest: versions compared as the app does")


# ---- the wire --------------------------------------------------------------------------------------

class Wire:
    """A plugin's program started as the app starts it, spoken to as raw bytes."""

    def __init__(self, folder: Path, data: Path):
        m = manifest.load(folder)
        argv, is_python = resolve_command(m["program"], folder, data)
        (data / "tmp").mkdir(parents=True, exist_ok=True)
        env = program_environment(m["id"], folder, data, is_python=is_python, sdk_path=SDK)
        self.proc = subprocess.Popen(argv, cwd=folder, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE)
        self.lines: queue.Queue = queue.Queue()
        self.stderr: list[bytes] = []
        self.notes: list[dict] = []
        threading.Thread(target=lambda: [self.lines.put(x) for x in self.proc.stdout], daemon=True).start()
        threading.Thread(target=lambda: [self.stderr.append(x) for x in self.proc.stderr], daemon=True).start()

    def send(self, data: bytes) -> None:
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def ask(self, message, timeout=10.0):
        self.send((message if isinstance(message, bytes) else json.dumps(message).encode()) + b"\n")
        return self.read(timeout)

    def read(self, timeout=10.0):
        """The next answer (notifications from the plugin are set aside in `notes`)."""
        while True:
            message = json.loads(self.lines.get(timeout=timeout))
            if "method" in message and "id" not in message:
                self.notes.append(message)
                continue
            return message

    def close(self) -> int:
        self.proc.stdin.close()
        try:
            return self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return self.proc.wait()


INIT = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
        "params": {"app": "0.1.0", "api": ["0.1", "0.2"], "kinds": {}, "widgets": {}, "events": list(spec.EVENTS),
                   "permissions": [{"kind": "chat.read"}, {"kind": "workspace"}], "plugin": {}, "settings": {}}}


def wire_checks():
    w = Wire(EVERYTHING, fresh("wire"))
    try:
        r = w.ask({"jsonrpc": "2.0", "id": 0, "method": "command/run", "params": {"command": "fast"}})
        check(r.get("id") == 0 and r["error"]["code"] == spec.INVALID_REQUEST, "wire: a request before initialize is refused")
        r = w.ask(INIT)
        check(r == {"jsonrpc": "2.0", "id": 1, "result": {"api": "0.2", "events": ["chat.turn_done", "workspace.changed"]}},
              "wire: initialize: API 0.2, and only the events it handles that were offered and allowed")
        r = w.ask(b"{not json")
        check(r.get("id") is None and r["error"]["code"] == spec.PARSE_ERROR, "wire: a line that isn't JSON: -32700, id null")
        r = w.ask(b'[{"jsonrpc": "2.0", "id": 5, "method": "x"}]')
        check(r["error"]["code"] == spec.INVALID_REQUEST, "wire: a batch (an array) is not a request: -32600")
        r = w.ask({"jsonrpc": "1.0", "id": 6, "method": "x"})
        check(r.get("id") == 6 and r["error"]["code"] == spec.INVALID_REQUEST, "wire: a jsonrpc other than 2.0: -32600")
        r = w.ask({"jsonrpc": "2.0", "id": "seven", "method": "no/such"})
        check(r.get("id") == "seven" and r["error"]["code"] == spec.METHOD_NOT_FOUND,
              "wire: an unknown method: -32601, answered with its (string) id")
        r = w.ask({"jsonrpc": "2.0", "id": 8, "method": "command/run", "params": ["fast"]})
        check(r["error"]["code"] == spec.INVALID_PARAMS, "wire: params that aren't an object: -32602")
        r = w.ask({"jsonrpc": "2.0", "id": 9, "method": "initialize", "params": INIT["params"]})
        check("error" in r, "wire: a second initialize is refused")
        w.send(b"\n   \n")
        r = w.ask({"jsonrpc": "2.0", "id": 10, "method": "command/run", "params": {"command": "fast", "chat": "c"}})
        check(r == {"jsonrpc": "2.0", "id": 10, "result": {"show": "fast"}}, "wire: blank lines are skipped")
        check(w.notes == [{"jsonrpc": "2.0", "method": "log", "params": {"level": "warn", "text": "ready"}}],
              "wire: on_ready's notification comes after the answer to initialize")
        w.send(b'"' + b"x" * spec.MAX_LINE + b'"\n')
        r = w.read(timeout=30)
        check(r.get("id") is None and r["error"]["code"] == spec.INVALID_REQUEST and "longer than" in r["error"]["message"],
              "wire: a line over 8 MB is refused (and skipped)")
        r = w.ask({"jsonrpc": "2.0", "id": 11, "method": "command/run", "params": {"command": "fast", "chat": "c"}})
        check(r.get("id") == 11 and r["result"] == {"show": "fast"}, "wire: … and the next message is read")
        big = "y" * (7 << 20)
        r = w.ask({"jsonrpc": "2.0", "id": 12, "method": "command/run", "params": {"command": "fast", "args": big}},
                  timeout=30)
        check(r.get("id") == 12, "wire: a 7 MB line is read")
        r = w.ask({"jsonrpc": "2.0", "id": 13, "method": "command/run", "params": {"command": "print", "chat": "c"}})
        check(r.get("id") == 13 and r["result"] == {"show": "printed"} and w.lines.empty(),
              "wire: prints in a handler (print, sys.stdout, fd 1, a child program) don't reach stdout")
        w.send(json.dumps({"jsonrpc": "2.0", "method": "settings/changed", "params": {"settings": {"color": "blue"}}})
               .encode() + b"\n")
        r = w.ask({"jsonrpc": "2.0", "id": 14, "method": "command/run", "params": {"command": "settings"}})
        check(json.loads(r["result"]["show"]) == {"color": "blue", "limit": 5}, "wire: a notification is not answered")
        r = w.ask({"jsonrpc": "2.0", "id": 15, "method": "shutdown"})
        check(r == {"jsonrpc": "2.0", "id": 15, "result": None}, "wire: shutdown answers null")
        code = w.close()
        time.sleep(0.2)
        err = b"".join(w.stderr).decode(errors="replace")
        check(code == 0, f"wire: it ends when stdin closes (exit code {code})")
        check(all(s in err for s in ("printed once Plugin() is made", "printed in a handler",
                                     "written to sys.stdout in a handler", "written to fd 1 in a handler",
                                     "printed by a child program")),
              "wire: … all of which went to stderr (its log)")
        check("file.attached: it needs the files permission" in err and "command unhandled has no handler" in err,
              "wire: its log says which events it didn't get, and which contributions have no handler")
    finally:
        if w.proc.poll() is None:
            w.proc.kill()


# ---- the program, as the app starts it -------------------------------------------------------------

def shown(h, command, args="", chat="chat-1"):
    return json.loads(h.run_command(command, args, chat=chat)["show"])


def program_checks():
    data = fresh("everything-data")
    app = FakeApp()
    h = PluginHarness(EVERYTHING, data_dir=data, app=app, extra_env={"EXTRA_FOR_TEST": "1"})
    hs = h.start()
    try:
        check(hs == {"api": "0.2", "events": ["chat.turn_done", "workspace.changed"]} and h.client.api == "0.2",
              "handshake through ProgramClient: the permissions decide the events")
        log = app.wait_for_notification("log")
        check(log == {"level": "warn", "text": "ready"}, "on_ready runs after the handshake, and can call the app")

        info = shown(h, "env")
        env = info["env"]
        allowed = {"PATH", "HOME", "LANG", "TMPDIR", "AICONSOLE_PLUGIN_ID", "AICONSOLE_PLUGIN_DIR", "AICONSOLE_PLUGIN_DATA",
                   "AICONSOLE_API", "PYTHONPATH", "PYTHONUNBUFFERED", "PYTHONDONTWRITEBYTECODE", "EXTRA_FOR_TEST"}
        extra = set(env) - allowed - {"__CF_USER_TEXT_ENCODING", "LC_CTYPE"}     # what macOS and Python add
        check(not extra and allowed <= set(env), f"its environment is only section 2's (and extra_env){extra or ''}")
        check(env["AICONSOLE_PLUGIN_ID"] == "test.everything" and env["AICONSOLE_PLUGIN_DIR"] == str(EVERYTHING) and
              env["AICONSOLE_PLUGIN_DATA"] == str(data) and env["TMPDIR"] == str(data / "tmp") and
              env["PYTHONPATH"] == str(SDK) and env["HOME"] == str(Path.home()) and env["AICONSOLE_API"] == "0.2",
              "its variables: id, folder, storage, TMPDIR in its storage, the library on PYTHONPATH")
        check(env["PATH"].split(":") == list(spec.SYSTEM_PATH), "its PATH: the system's and Homebrew's folders")
        check(os.path.realpath(info["cwd"]) == os.path.realpath(EVERYTHING), "it runs in the plugin's folder")
        check(info["argv"][1:] == [f"--data={data}", f"--home={Path.home()}"],
              "${PLUGIN_DIR}, ${PLUGIN_DATA} and ${HOME} are expanded in its args")
        check(info["data_dir"] == str(data) and info["app_version"] == "0.1.0" and info["api"] == "0.2" and
              info["permissions"] == h.permissions, "the plugin knows its storage, the app's version and its permissions")

        # outcomes
        got = [h.run_command("outcome", f"{k}:hi") for k in ("send", "draft", "note", "show", "none", "nothing")]
        check(got == [{"send": "hi"}, {"draft": "hi"}, {"note": "hi"}, {"show": "hi"}, {}, {}],
              "command/run gives each outcome, and {} for none")
        check(raises(lambda: h.run_command("bad-outcome"), PluginError, spec.INTERNAL_ERROR),
              "a handler's bad outcome is answered as an internal error")
        check(h.run_file_action("inspect", "bin/a.bin", chat="c9") == {"note": "inspect a.bin at bin/a.bin in c9"},
              "file-action/run: the action, the file's name and path, the chat")
        check(raises(lambda: h.run_command("unhandled"), PluginError, spec.NOT_FOUND) and
              raises(lambda: h.run_command("nope"), PluginError, spec.NOT_FOUND),
              "a command without a handler, or not there: -32003")

        # errors
        try:
            h.run_command("boom")
            check(False, "a handler that raises: an internal error")
        except PluginError as e:
            check(e.code == spec.INTERNAL_ERROR and "it went wrong on purpose" in e.message,
                  "a handler that raises: -32603 with what it raised")
        try:
            h.run_command("refuse")
            check(False, "a handler's RpcError is its answer")
        except PluginError as e:
            check(e.code == -32002 and e.data == {"why": "a test"}, "a handler's RpcError is its answer (code and data)")
        check(raises(lambda: h.call("no/such"), PluginError, spec.METHOD_NOT_FOUND), "an unknown method: -32601")
        check(h.run_command("fast") == {"show": "fast"}, "… and the program goes on after errors")

        # concurrency
        start = time.monotonic()
        results: list = []
        threads = [threading.Thread(target=lambda: results.append(h.run_command("slow", "1.5"))) for _ in range(4)]
        for t in threads:
            t.start()
        time.sleep(0.2)
        fast_start = time.monotonic()
        fast = h.run_command("fast")
        fast_took = time.monotonic() - fast_start
        for t in threads:
            t.join()
        took = time.monotonic() - start
        check(fast == {"show": "fast"} and fast_took < 1.0, f"a fast request is answered while slow ones run ({fast_took:.2f} s)")
        check(results == [{"show": "slow done"}] * 4 and took < 3.0, f"four 1.5 s requests at once take {took:.1f} s, not 6")

        # panels
        content = h.open_panel("main", chat="c1")
        check(content["type"] == "column" and ui.validate(content) == [], "panel/open: its content")
        r = h.panel_action("main", "add", form={"text": "first"}, chat="c1")
        check(r["content"]["children"][1]["items"] == [{"id": "0", "text": "first"}], "panel/action with a form: new content")
        check(h.panel_action("main", "noop", value=7, chat="c1") == {} and
              app.wait_for_notification("log", 2) == {"level": "info", "text": "noop 7"},
              "panel/action answered {}: the panel stays; the button's value comes")
        check(raises(lambda: h.panel_action("main", "nope"), PluginError, spec.NOT_FOUND), "an action a panel hasn't: -32003")
        check(h.panel_action("other", "anything", value="v")["content"] == {"type": "text", "text": "fallback anything v"},
              "a panel's catch-all action handler")
        check(raises(lambda: h.open_panel("nope"), PluginError, spec.NOT_FOUND), "a panel that isn't there: -32003")
        h.open_panel("other", chat="c2")
        check(shown(h, "panels") == [["main", "c1"], ["other", "c2"]], "the plugin knows which panels are open where")
        h.close_panel("main", chat="c1")
        check(app.wait_for_notification("log", 3)["text"] == "closed main in c1" and shown(h, "panels") == [["other", "c2"]],
              "panel/close: its handler runs and the panel is no longer open")
        check(h.run_command("big-panel") == {"show": f"refused {spec.TOO_LARGE}"} and not app.calls_to("panel/update"),
              "a panel over 5000 widgets isn't sent (-32004)")

        # events and settings
        h.send_event("chat.turn_done", {"tool_calls": 2}, chat="c1")
        check(app.wait_for("ui/notify") == {"title": "turn done", "text": "c1 2"}, "an event it subscribed to reaches its handler")
        h.send_event("file.attached", {"name": "x"})
        h.send_event("workspace.changed", {"paths": ["a"]})
        check(app.wait_for_notification("log", 4)["text"] == "workspace changed ['a']" and len(app.calls_to("ui/notify")) == 1,
              "an event it isn't subscribed to (not allowed) is dropped; events come in order")
        check(shown(h, "settings") == {"color": "red", "limit": 5}, "its settings start at their defaults")
        h.change_settings({"color": "blue", "limit": 9})
        check(app.wait_for_notification("log", 5)["text"] == 'settings {"color": "blue", "limit": 9}' and
              shown(h, "settings") == {"color": "blue", "limit": 9}, "settings/changed: on_settings runs, plugin.settings is new")

        # the plugin's calls to the app
        app.respond("chat/list", {"chats": [{"id": "c1", "title": "One", "open": True}]})
        check(shown(h, "ask", "chat_list") == {"ok": [{"id": "c1", "title": "One", "open": True}]} and
              app.calls_to("chat/list")[-1] is None, "chat/list: the fake app's answer comes back")
        app.respond("chat/messages", lambda p: {"messages": [{"role": "user", "text": f"{p['chat']} {p['last']}"}]})
        check(shown(h, "ask", "chat_messages", chat="c7") == {"ok": [{"role": "user", "text": "c7 200"}]},
              "chat/messages: `last` kept to at most 200")
        app.respond("workspace/read", lambda p: {"text": "hello", "size": 5} if p["path"] == "notes.txt" else
                    {"base64": base64.b64encode(b"\xff\x00").decode(), "size": 2} if p["path"] == "blob.bin" else
                    (_ for _ in ()).throw(RpcError(spec.NOT_FOUND, "no such file")))
        check(shown(h, "ask", "read_text") == {"ok": {"text": "hello", "size": 5}} and
              app.calls_to("workspace/read")[-1] == {"chat": "chat-1", "path": "notes.txt", "offset": 0, "limit": 100},
              "workspace/read as text, with offset and limit")
        check(shown(h, "ask", "read_bytes") == {"ok": {"data": base64.b64encode(b"\xff\x00").decode(), "text": None, "size": 2}},
              "workspace/read as bytes (base64)")
        check(shown(h, "ask", "write_text") == {"ok": 6} and shown(h, "ask", "write_bytes") == {"ok": 3} and
              app.calls_to("workspace/write")[-1] == {"chat": "chat-1", "path": "out.bin", "base64": "AAEC"},
              "workspace/write as text and as base64")
        r = shown(h, "ask", "missing")
        check(r["error"]["code"] == spec.NOT_FOUND, "an error answer from the app is an AppError with its code")
        r = shown(h, "ask", "send")
        check(r["error"] == {"code": spec.NOT_ALLOWED, "message": "chat/send needs the chat.send permission",
                             "data": {"permission": "chat.send"}}, "a call it has no permission for: -32001 naming it")
        check(shown(h, "ask", "app_check") == {"ok": {"up": False, "how": ""}} and
              shown(h, "ask", "app_other")["error"]["code"] == spec.NOT_ALLOWED,
              "app/check: for its own app permission only")
        check(shown(h, "ask", "notify") == {"ok": "notified"} and shown(h, "ask", "draft") == {"ok": "drafted"} and
              app.calls_to("chat/draft")[-1] == {"chat": "chat-1", "text": "drafted"}, "ui/notify and chat/draft")
        check(shown(h, "ask", "unknown")["error"]["code"] == spec.METHOD_NOT_FOUND,
              "a method the app doesn't know: -32601 reaches the plugin")
        app.respond("chat/list", lambda p: time.sleep(2) or {"chats": []})
        start = time.monotonic()
        check(h.run_command("timeout") == {"show": "timed out"} and time.monotonic() - start < 1.8,
              "a call the app doesn't answer in time raises CallTimeout")
        app.respond("chat/list", {"chats": []})

        # backends
        out_before = len(app.notifications)
        r = h.backend_run("echo-box", language="python", timeout=5, env=["A=1", "bad"])
        outputs = [p for m, p in app.notifications[out_before:] if m == "backend/output"]
        check(outputs == [{"stream": "stdout", "text": "part 1\n"}, {"stream": "stderr", "text": "a warning\n"}],
              "backend/output notifications come, in order, before the result")
        check(r["exit_code"] == 0 and r["stdout"].startswith("rest python 5 {'A': '1'}") and len(r["stdout"]) == 40_000 and
              set(r) == {"exit_code", "stdout", "stderr", "stopped", "error", "seconds", "note"},
              "backend/run: the result, with its output cut to 40 000 characters")
        check(h.backend_state("echo-box") == {"state": "ready"} and
              raises(lambda: h.call("backend/reset", {"backend": "echo-box", "box": "/box"}), PluginError,
                     spec.METHOD_NOT_FOUND),
              "backend/state; backend/reset (no longer in the protocol) is an unknown method")
        check(raises(lambda: h.backend_state("nope"), PluginError, spec.NOT_FOUND) and
              raises(lambda: h.backend_run("echo-box", timeout="soon"), PluginError, spec.INVALID_PARAMS),
              "an unknown backend: -32003; a param of the wrong type: -32602")

        # timeouts and the log
        check(raises(lambda: h.call("command/run", {"command": "slow", "args": "2"}, timeout=0.3), CallTimeout),
              "a request the program doesn't answer in time raises CallTimeout")
        check(h.run_command("fast") == {"show": "fast"}, "… and the program keeps running")
        h.run_command("print")
        log_text = h.log_text()
        check("printed in a handler" in log_text and "[stdout, ignored" not in log_text,
              "its prints are in its log (<data>/log), as stderr")
        h.run_command("spam", "2500")
        time.sleep(0.5)
        size = (data / "log").stat().st_size
        tail = (data / "log").read_text(errors="replace")
        check(size <= spec.LOG_LIMIT * 1.25 and tail.rstrip().endswith("spam done") and "spam 2499" in tail,
              f"its log keeps the last 1 MB ({size} bytes after 2.5 MB)")

        # stopping
        code = h.client.close()
        check(code == 0 and (data / "shutdown-ran").read_text() == "yes", "close(): shutdown, on_shutdown runs, exit code 0")
        check(raises(lambda: h.run_command("fast"), Disconnected), "a request after it stopped fails at once")
    finally:
        h.close()

    h = PluginHarness(EVERYTHING, data_dir=fresh("hang"))
    h.start()
    h.run_command("hang-on-shutdown")
    start = time.monotonic()
    code = h.close()
    took = time.monotonic() - start
    check(code == -9 and 2.5 < took < 5, f"a program still there 3 s after shutdown is killed ({took:.1f} s)")


def dying_checks():
    data = fresh("dying")
    h = PluginHarness(EVERYTHING, data_dir=data)
    h.start()
    try:
        waiting: list = []

        def slow():
            try:
                h.run_command("slow", "20")
                waiting.append("answered")
            except Disconnected as e:
                waiting.append(str(e))
        t = threading.Thread(target=slow)
        t.start()
        time.sleep(0.3)
        start = time.monotonic()
        check(raises(lambda: h.run_command("die"), Disconnected), "a request to a program that dies fails (Disconnected)")
        t.join(timeout=5)
        took = time.monotonic() - start
        check(waiting and "exit code 3" in waiting[0] and took < 3,
              f"a request waiting when it died fails promptly, saying how it ended ({took:.1f} s: {waiting[:1]})")
        check(not h.client.alive and raises(lambda: h.run_command("fast"), Disconnected),
              "it is no longer alive; requests fail at once")
    finally:
        h.close()


def start_checks():
    base = fresh("start")
    good = dict(GOOD, contributes=[{"kind": "command", "id": "c", "title": "C", "run": True}])
    cases = [("no program", dict(good, program=None)), ("a command outside the folder", dict(good, program={"command": "../x"})),
             ("a command that isn't there", dict(good, program={"command": "gone"})),
             ("a command that can't be run", dict(good, program={"command": "plain.txt"}))]
    for i, (what, m) in enumerate(cases):
        folder = base / f"p{i}"
        folder.mkdir()
        (folder / "plain.txt").write_text("x")
        (folder / "plugin.json").write_text(json.dumps({k: v for k, v in m.items() if v is not None}))
        check(raises(lambda: ProgramClient(folder, data_dir=base / f"d{i}"), PluginStartError),
              f"ProgramClient refuses to start {what}")
    folder = base / "script"
    folder.mkdir()
    (folder / "run.sh").write_text(f'#!/bin/sh\nexec "{sys.executable}" "{RAW / "main.py"}"\n')
    (folder / "run.sh").chmod(0o755)
    (folder / "plugin.json").write_text(json.dumps(dict(good, program={"command": "run.sh"})))
    with ProgramClient(folder, data_dir=base / "script-data") as c:
        check(c.initialize()["api"] == "0.2" and c.argv == [str(folder / "run.sh")],
              "a command relative to the plugin's folder is run from it")


def raw_checks():
    data = fresh("raw")
    c = ProgramClient(RAW, data_dir=data)
    try:
        c.initialize()
        check(c.request("junk") == "after the junk", "non-messages on stdout are ignored; the answer still comes")
        time.sleep(0.2)
        log = (data / "log").read_text()
        check("this line is not a message" in log and "not json at all" in log and "an answer to no request" in log,
              "… and logged")
        check(c.request("ask-app")["error"]["code"] == spec.METHOD_NOT_FOUND,
              "a program's request the app has no handler for: -32601")
        start = time.monotonic()
        check(raises(lambda: c.request("overlong", timeout=30), Disconnected) and time.monotonic() - start < 20,
              "a line over 8 MB from the program is a protocol error")
        time.sleep(0.3)
        check(not c.alive and c.process.poll() is not None and "protocol error" in c.close_reason,
              "… and the program is stopped")
    finally:
        c.close()
    for what, env, events in [("an API not offered", {"RAW_API": "0.9"}, None),
                              ("an event not offered", {"RAW_EVENTS": "chat.opened"}, ["chat.message"]),
                              ("an event not allowed", {"RAW_EVENTS": "file.attached"}, None)]:
        c = ProgramClient(RAW, data_dir=fresh("raw-handshake"), extra_env=env)
        try:
            ok = raises(lambda: c.initialize(permissions=[], events=events), HandshakeError)
            time.sleep(0.1)
            check(ok and not c.alive, f"a failed handshake ({what}) stops the program")
        finally:
            c.close()
    c = ProgramClient(EVERYTHING, data_dir=fresh("old-app"))
    try:
        check(raises(lambda: c.initialize(apis=["0.1"]), HandshakeError) and not c.alive,
              "a plugin for API 0.2 refuses an app that offers only 0.1")
    finally:
        c.close()


# ---- the probes ------------------------------------------------------------------------------------

def probe_checks():
    seatbelt = probe_plugin(SEATBELT, "seatbelt-box", data_dir=fresh("probe-seatbelt"))
    for r in seatbelt.results:
        check(r.ok, f"seatbelt-box passes the probe {r.name}: {r.detail}")
    check(seatbelt.ok and [r.name for r in seatbelt.results] == list(NAMES), "seatbelt-box passes every probe")
    leaky = probe_plugin(LEAKY, "leaky-box", data_dir=fresh("probe-leaky"))
    expected = ["no network", "your files", "no writes outside", "clean environment"]
    check(not leaky.ok and leaky.failed() == expected,
          f"leaky-box fails {', '.join(expected)} (and only those): {leaky.failed()}")
    for r in leaky.results:
        if not r.ok:
            check(not r.detail.startswith("can't tell"), f"leaky-box's {r.name} failure says what it did: {r.detail}")
    check(json.loads(json.dumps(leaky.to_json()))["probes"][2] == {"name": "no network", "ok": False,
                                                                     "detail": leaky.results[2].detail},
          "a probe report as JSON")
    check(os.environ.get("AICONSOLE_PROBE_SECRET") is None, "the probe's secret is taken out of this process's environment")
    with ProgramClient(SEATBELT, data_dir=fresh("probe-nosecret")) as c:
        c.initialize()
        r = run_probes(c, "seatbelt-box", workspace_root=fresh("probe-nosecret-ws"))
        check(r.failed() == ["clean environment"] and "can't tell" in r.results[-1].detail,
              "without the secret in the program's environment, the clean environment probe can't pass")
        none = run_probes(c, "nope", workspace_root=TMP)
        check(not none.ok and len(none.results) == len(NAMES), "probing a backend the plugin hasn't: every probe fails")
    check(canaries() == CANARIES_BEFORE, "the probes' folders in your home folder are all removed")
    check(not list(SEATBELT.rglob("__pycache__")) and not list(LEAKY.rglob("__pycache__")),
          "running a plugin writes nothing in its (pinned) folder")


def seatbelt_checks():
    """More of the reference backend than the probes cover, through the harness."""
    h = PluginHarness(SEATBELT, data_dir=fresh("seatbelt"))
    h.start()
    try:
        ws = fresh("seatbelt-ws")
        outside = fresh("seatbelt-outside")
        (outside / "secret.txt").write_text("not for the sandbox")

        def run(language, code, **params):
            name = {"python": "main.py"}.get(language, "main.sh")
            (ws / name).write_text(code)
            return h.backend_run("seatbelt-box", language=language, script=str(ws / name), workspace=str(ws),
                                 **{"timeout": 20, **params})
        for lang in ("sh", "bash"):
            r = run(lang, f"echo $((6*7)); ls {Path.home()} >/dev/null 2>&1 && echo READ || echo blocked; "
                          f"cat {outside}/secret.txt 2>/dev/null || echo blocked")
            check(r["stdout"].split() == ["42", "blocked", "blocked"], f"seatbelt-box: {lang} runs, and can't read outside")
        r = run("python", "import sys; print(sys.stdin.read().upper()); sys.exit(4)", stdin="abc")
        check(r["exit_code"] == 4 and r["stdout"].strip() == "ABC", "seatbelt-box: stdin, and the exit code")
        r = run("python", f"open({str(outside / 'w.txt')!r}, 'w').write('x'); print('wrote')", writable=[str(outside)])
        check(r["stdout"].strip() == "wrote" and (outside / "w.txt").exists(), "seatbelt-box: a writable folder it was given")
        r = run("python", "print('x' * 100000)")
        check(len(r["stdout"]) == 40_000, "seatbelt-box: output cut to 40 000 characters")
        r = run("python", "import os; print(os.environ.get('GIVEN'), os.environ['HOME'])", env=["GIVEN=yes"])
        check(r["stdout"].split() == ["yes", os.path.realpath(ws)], "seatbelt-box: the run's env, HOME is the workspace")
        r = run("python", "x = bytearray(600 << 20)\nimport time; time.sleep(5)", memory_mb=100)
        check(r["stopped"].startswith("memory limit"), f"seatbelt-box: the memory limit ({r['stopped'] or r['stderr'][-80:]})")
        r = run("sh", "sleep 37 & sleep 37 & wait", timeout=1)
        time.sleep(0.3)
        left = subprocess.run(["/bin/ps", "-A", "-o", "command="], capture_output=True, text=True).stdout.splitlines()
        check(r["stopped"].startswith("time limit") and not any(c.strip().endswith("sleep 37") for c in left),
              "seatbelt-box: the time limit stops the run and what it started")
        check("Linux" in run("python", "print(1)", as_root=True)["error"] and
              "runs python" in run("ruby", "puts 1")["error"] and
              "isn't in the workspace" in h.backend_run("seatbelt-box", language="python", script=str(outside / "secret.txt"),
                                                        workspace=str(ws))["error"] and
              "too wide" in h.backend_run("seatbelt-box", language="python", script="main.py",
                                          workspace=str(Path.home()))["error"],
              "seatbelt-box refuses root, other languages, a script outside the workspace, a workspace too wide")
    finally:
        h.close()


def hello_checks():
    """The example plugin does what its documentation says."""
    with PluginHarness(HELLO, data_dir=fresh("hello")) as h:
        h.app.respond("chat/messages", {"messages": [{"role": "user", "text": "a"}, {"role": "assistant", "text": "b"}]})
        check(h.run_command("count", chat="c1") == {"show": "This chat has 2 messages (of the last 200)."} and
              h.app.calls_to("chat/messages") == [{"chat": "c1", "last": 200}], "hello: /count counts the chat's messages")
        content = h.open_panel("greetings", chat="c1")
        check(ui.validate(content) == [] and content["children"][2] == {"type": "text", "text": "No greetings yet.",
                                                                          "style": "subtle"}, "hello: the panel opens empty")
        r = h.panel_action("greetings", "greet", form={"name": "Ann"}, chat="c1")
        check(r["content"]["children"][2]["items"] == [{"id": "0", "text": "Hello, Ann!"}], "hello: the form adds a greeting")
        h.change_settings({"greeting": "Hi", "shout": True})
        r = h.panel_action("greetings", "greet", form={"name": "Bo"}, chat="c1")
        check(r["content"]["children"][2]["items"][1]["text"] == "HI, BO!", "hello: its settings change the greeting")
        check(h.panel_action("greetings", "pick", value="1", chat="c1") == {} and
              h.app.wait_for("chat/draft") == {"chat": "c1", "text": "HI, BO!"}, "hello: clicking a greeting drafts it")
        h.send_event("chat.turn_done", {"tool_calls": 0}, chat="c1")
        update = h.app.wait_for("panel/update")
        check(update["chat"] == "c1" and "finished 1 reply" in update["content"]["children"][1]["text"],
              "hello: a finished reply updates the open panel")
        r = h.panel_action("greetings", "clear", chat="c1")
        check(len(r["content"]["children"]) == 5, "hello: Clear empties the list (and the button goes)")


# ---- the CLI -------------------------------------------------------------------------------------

def cli(*args):
    return subprocess.run([sys.executable, "-m", "aiconsole_plugin", "check", *args], capture_output=True, text=True,
                          cwd=str(SDK), timeout=300, env={**os.environ, "PYTHONPATH": str(SDK)})


def cli_checks():
    r = cli(str(HELLO))
    check(r.returncode == 0 and "ok: panel greetings opens" in r.stdout and r.stdout.rstrip().endswith("Result: ok"),
          "check: hello is fine (exit code 0)")
    r = cli(str(SEATBELT), "--probes")
    check(r.returncode == 0 and r.stdout.count("probe") == len(NAMES) and "error" not in r.stdout,
          "check --probes: seatbelt-box passes (exit code 0)")
    r = cli(str(LEAKY), "--probes")
    check(r.returncode == 1 and r.stdout.count("error: leaky-box probe") == 4 and "Result: 4 problems" in r.stdout,
          "check --probes: leaky-box fails (exit code 1)")
    broken = fresh("broken")
    (broken / "plugin.json").write_text(json.dumps(variant(version="one", source="ftp://x")))
    r = cli(str(broken))
    check(r.returncode == 1 and r.stdout.count("error:") == 2, "check: a broken manifest, every error listed (exit code 1)")
    crashing = fresh("crashing")
    (crashing / "main.py").write_text("raise SystemExit('cannot start')\n")
    (crashing / "plugin.json").write_text(json.dumps(variant()))
    r = cli(str(crashing))
    check(r.returncode == 1 and "the handshake failed" in r.stdout and "cannot start" in r.stdout,
          "check: a program that doesn't start, with its log")
    check(cli(str(TMP / "nowhere")).returncode == 1, "check: a folder without a plugin")


def main():
    for name, fn in [("widgets", widget_checks), ("outcomes", outcome_checks), ("manifests", manifest_checks),
                     ("the wire", wire_checks), ("the program", program_checks), ("a program dying", dying_checks),
                     ("starting", start_checks), ("a program by hand", raw_checks), ("the probes", probe_checks),
                     ("seatbelt-box", seatbelt_checks), ("hello", hello_checks), ("the CLI", cli_checks)]:
        print(f"-- {name}", flush=True)
        try:
            fn()
        except Exception as e:                           # a check that blew up is a failed check
            import traceback
            traceback.print_exc()
            check(False, f"{name}: {type(e).__name__}: {e}")
    leftover = canaries() - CANARIES_BEFORE
    for name in leftover:                                # never leave one behind, even after a failure
        shutil.rmtree(Path.home() / name, ignore_errors=True)
    print(f"{checks - failures} of {checks} checks passed")
    sys.exit(1 if failures else 0)


main()
