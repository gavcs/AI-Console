"""A plugin that uses every part of aiconsole_plugin, for tests/sdk_checks.py."""
import base64
import json
import os
import subprocess
import sys
import threading
import time

from aiconsole_plugin import (AppError, Backend, CallTimeout, Event, PanelAction, PanelOpen, Plugin,
                              RpcError, RunRequest, RunResult, outcome, ui)

plugin = Plugin()
print("printed once Plugin() is made")                 # must reach the log, never the protocol
hang_on_shutdown = threading.Event()
items: list[str] = []


def main_panel() -> dict:
    return ui.column(
        ui.text("Main", style="title"),
        ui.list([ui.item(str(i), text) for i, text in enumerate(items)], action="pick"),
        ui.form("add", [ui.field("text", "Text", default="")], "Add", "add"),
        ui.button("No change", action="noop", value=7))


def as_json(value) -> dict:
    return outcome.show(json.dumps(value, sort_keys=True))


@plugin.command("fast")
def fast(run):
    return outcome.show("fast")


@plugin.command("slow")
def slow(run):
    time.sleep(float(run.args or 2))
    return outcome.show("slow done")


@plugin.command("boom")
def boom(run):
    raise ValueError("it went wrong on purpose")


@plugin.command("refuse")
def refuse(run):
    raise RpcError(-32002, "no, on purpose", {"why": "a test"})


@plugin.command("outcome")
def give(run):
    kind, _, text = run.args.partition(":")
    return {"none": lambda t: None, "nothing": lambda t: outcome.nothing(), "send": outcome.send,
            "draft": outcome.draft, "note": outcome.note, "show": outcome.show}[kind](text)


@plugin.command("bad-outcome")
def bad(run):
    return {"show": "one", "send": "two"}


def _call(what: str, chat: str):
    if what == "chat_list":
        return plugin.chat_list()
    if what == "chat_messages":
        return plugin.chat_messages(chat, last=500)
    if what == "read_text":
        f = plugin.workspace_read(chat, "notes.txt", limit=100)
        return {"text": f.text, "size": f.size}
    if what == "read_bytes":
        f = plugin.workspace_read(chat, "blob.bin")
        return {"data": base64.b64encode(f.data).decode(), "text": f.text, "size": f.size}
    if what == "write_text":
        return plugin.workspace_write(chat, "out.txt", "héllo")
    if what == "write_bytes":
        return plugin.workspace_write(chat, "out.bin", b"\x00\x01\x02")
    if what == "list":
        return plugin.workspace_list(chat)
    if what == "app_check":
        return plugin.app_check("tool")
    if what == "app_other":
        return plugin.app_check("not-mine")
    if what == "notify":
        plugin.notify("Title", "Text")
        return "notified"
    if what == "draft":
        plugin.draft(chat, "drafted")
        return "drafted"
    if what == "send":
        plugin.send(chat, "sent")
        return "sent"
    if what == "missing":
        return plugin.workspace_read(chat, "missing.txt").text
    if what == "unknown":
        return plugin.call("frobnicate/now", {})
    raise ValueError(what)


@plugin.command("ask")
def ask(run):
    try:
        return as_json({"ok": _call(run.args, run.chat)})
    except AppError as e:
        return as_json({"error": {"code": e.code, "message": e.message, "data": e.data}})


@plugin.command("timeout")
def timeout(run):
    try:
        plugin.call("chat/list", timeout=0.5)
    except CallTimeout:
        return outcome.show("timed out")
    return outcome.show("answered")


@plugin.command("die")
def die(run):
    os._exit(3)


@plugin.command("env")
def env(run):
    return as_json({"env": dict(os.environ), "cwd": os.getcwd(), "argv": sys.argv, "data_dir": str(plugin.data_dir),
                    "app_version": plugin.app_version, "api": plugin.api, "events": plugin.events,
                    "permissions": plugin.permissions})


@plugin.command("settings")
def settings(run):
    return as_json(plugin.settings)


@plugin.command("panels")
def panels(run):
    return as_json(sorted([list(p) for p in plugin.open_panels]))


@plugin.command("print")
def stray(run):
    print("printed in a handler")
    sys.stdout.write("written to sys.stdout in a handler\n")
    os.write(1, b"written to fd 1 in a handler\n")
    subprocess.run(["/bin/echo", "printed by a child program"])
    return outcome.show("printed")


@plugin.command("spam")
def spam(run):
    line = "x" * 1000
    for i in range(int(run.args or 3000)):
        print(f"spam {i} {line}", file=sys.stderr)
    print("spam done", file=sys.stderr, flush=True)
    return outcome.show("spammed")


@plugin.command("big-panel")
def big_panel(run):
    try:
        plugin.update_panel("main", ui.column([ui.text("x")] * 5001))
    except RpcError as e:
        return outcome.show(f"refused {e.code}")
    return outcome.show("sent")


@plugin.command("hang-on-shutdown")
def hang(run):
    hang_on_shutdown.set()
    return outcome.show("will hang")


@plugin.file_action("inspect")
def inspect(run):
    return outcome.note(f"{run.action} {run.file.name} at {run.file.path} in {run.chat}")


@plugin.panel("main")
def open_main(panel: PanelOpen):
    return main_panel()


@plugin.action("main", "add")
def add(action: PanelAction):
    items.append(str(action.form.get("text", "")))
    return main_panel()


@plugin.action("main", "noop")
def noop(action: PanelAction):
    plugin.log(f"noop {action.value}")
    return None


@plugin.panel_closed("main")
def closed(panel: PanelOpen):
    plugin.log(f"closed {panel.panel} in {panel.chat}")


@plugin.panel("other")
def open_other(panel: PanelOpen):
    return ui.text("other")


@plugin.action("other")
def other_action(action: PanelAction):
    return ui.text(f"fallback {action.action} {action.value}")


@plugin.on("chat.turn_done")
def turn_done(event: Event):
    plugin.notify("turn done", f"{event.chat} {event.data.get('tool_calls')}")


@plugin.on("file.attached")
def attached(event: Event):
    plugin.notify("attached", event.data.get("name", ""))


@plugin.on("workspace.changed")
def changed(event: Event):
    plugin.log(f"workspace changed {event.data.get('paths')}")


@plugin.on_settings
def settings_changed(values: dict):
    plugin.log(f"settings {json.dumps(values, sort_keys=True)}")


@plugin.on_ready
def ready():
    plugin.log("ready", level="warn")


@plugin.on_shutdown
def shutdown():
    (plugin.data_dir / "shutdown-ran").write_text("yes")
    if hang_on_shutdown.is_set():
        time.sleep(10)


@plugin.backend("echo-box")
class EchoBox(Backend):
    def run(self, run: RunRequest) -> RunResult:
        run.output("stdout", "part 1\n")
        run.output("stderr", "a warning\n")
        return RunResult(exit_code=0, stdout=f"rest {run.language} {run.timeout:g} {run.environment()}\n" + "y" * 50_000,
                         seconds=0.01)


plugin.run()
