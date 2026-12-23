"""aiconsole_plugin: write AI Console plugins in Python (docs/plugin-protocol.md).

The app puts this library on PYTHONPATH for a plugin whose program is `python3`,
so there is nothing to install.

    from aiconsole_plugin import Plugin, outcome, ui

Modules: `ui` (panel widgets), `outcome` (what commands give back), `client` (the
app's side: ProgramClient), `probes` (the sandbox backend probes), `harness`
(testing a plugin), `manifest` (checking a plugin.json), `spec` (the protocol's
constants).
"""
import sys

# A plugin's folder is pinned (every file hashed at install), so nothing may write there:
# not even Python's cache of a module the plugin imports after this one.
sys.dont_write_bytecode = True

from . import outcome, spec, ui  # noqa: E402
from .backend import Backend, BackendState, RunRequest, RunResult  # noqa: E402
from .plugin import (CommandRun, Event, FileActionRun, FileRef, PanelAction, PanelOpen, Plugin,  # noqa: E402
                     WorkspaceFile)
from .protocol import AppError, CallTimeout, Disconnected, PluginError, RpcError  # noqa: E402

__version__ = "0.2.0"

__all__ = [
    "Plugin", "Backend", "BackendState", "RunRequest", "RunResult",
    "CommandRun", "FileActionRun", "FileRef", "PanelOpen", "PanelAction", "Event", "WorkspaceFile",
    "RpcError", "AppError", "PluginError", "CallTimeout", "Disconnected",
    "outcome", "ui", "spec",
]
