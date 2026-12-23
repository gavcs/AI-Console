#!/usr/bin/env python3
"""Moved: the Ghidra bridge is part of the Reverse engineering plugin
(github.com/gavcs/aiconsole-reverse-engineering), no longer of the app. This runs the
plugin's, for Ghidra servers set up before it moved (their command names
${APP_PYTHON}/ghidra_bridge.py): it looks for the plugin where the app keeps plugins
(installed, or in development) and runs its ghidra_bridge.py if the plugin is on."""
import hashlib
import json
import os
import runpy
import sys

PLUGIN = "gavcs.reverse-engineering"


def data_dir() -> str:
    return os.environ.get("AI_CONSOLE_DATA_DIR") or os.path.expanduser(
        "~/Library/Application Support/io.github.gavcs.ai-console")


def find() -> tuple[str, str]:
    """(the plugin's folder, "") or ("", why it can't be used)."""
    here = os.path.dirname(os.path.abspath(__file__))
    bundled = os.path.join(here, "..", "plugins", PLUGIN)
    if os.path.isfile(os.path.join(bundled, "ghidra_bridge.py")):
        return bundled, ""
    data = data_dir()
    try:
        with open(os.path.join(data, "plugins.json"), encoding="utf-8") as f:
            record = json.load(f).get("plugins", {}).get(PLUGIN)
    except (OSError, ValueError, AttributeError):
        record = None
    if not isinstance(record, dict):
        return "", ("the Reverse engineering plugin is not installed: install it in AI Console's Settings → "
                    "Plugins (github.com/gavcs/aiconsole-reverse-engineering)")
    if not record.get("on"):
        return "", "the Reverse engineering plugin is off: turn it on in AI Console's Settings → Plugins"
    if record.get("origin") == "development":
        return str(record.get("path", "")), ""
    folder = os.path.join(data, "plugins", PLUGIN)
    for rel, sha in (record.get("files") or {}).items():          # pinned, as the app checks it
        try:
            with open(os.path.join(folder, rel), "rb") as f:
                ok = hashlib.sha256(f.read()).hexdigest() == sha
        except OSError:
            ok = False
        if not ok:
            return "", (f"the Reverse engineering plugin's {rel} changed since it was installed: install it "
                        "again in AI Console's Settings → Plugins")
    return folder, ""


folder, why = find()
bridge = os.path.join(folder, "ghidra_bridge.py") if folder else ""
if why or not os.path.isfile(bridge):
    print(f"ghidra_bridge: {why or 'the Reverse engineering plugin has no ghidra_bridge.py'}", file=sys.stderr)
    sys.exit(2)
sys.argv[0] = bridge
runpy.run_path(bridge, run_name="__main__")
