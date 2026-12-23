"""The fixed facts of the plugin protocol (docs/plugin-protocol.md), in one place.

Everything else in the library takes its version numbers, limits and names from
here, so a change to the protocol is a change to this file first.
"""
from __future__ import annotations

import re

# ---- versions ---------------------------------------------------------------------------------

MANIFEST_FORMAT = 1
APIS = ("0.1", "0.2")            # the plugin APIs an app with API 0.2 takes
SDK_API = "0.2"                  # the API this library speaks for a plugin's program
APP_VERSION = "0.1.0"            # what the client says it is when no version is given

# Kinds of contribution and the newest version of each (section 1, and docs/plugins.md section 5).
KINDS_0_1 = {"tool-server": 1, "system": 1, "switch": 1}
KINDS_0_2 = {"command": 1, "file-action": 1, "chat-preset": 1, "panel": 1, "card": 1,
             "settings": 1, "sandbox-backend": 1}
KINDS = {**KINDS_0_1, **KINDS_0_2}
LATER_KINDS = ("provider",)      # reserved names, not taken by any app yet

# Kinds whose contributions need the plugin's program.
PROGRAM_KINDS = ("panel", "sandbox-backend")

# Widgets of panel v1 (section 5) and the version of each.
WIDGETS = {"column": 1, "row": 1, "text": 1, "code": 1, "hex": 1, "list": 1, "table": 1, "tree": 1,
           "button": 1, "form": 1, "separator": 1, "link": 1}
TEXT_STYLES = ("body", "title", "subtle", "warning", "error", "mono")

# Events (section 6): name -> the permission it needs ("" for none).
EVENTS = {
    "chat.opened": "chat.read",
    "chat.message": "chat.read",
    "chat.turn_done": "chat.read",
    "chat.tool_call": "chat.read",
    "run.finished": "chat.read",
    "file.attached": "files",
    "workspace.changed": "workspace",
    "app.quitting": "",
}

# Permission kinds (docs/plugins.md section 9).
PERMISSIONS = ("storage", "chat.read", "chat.write", "chat.send", "workspace", "files", "app",
               "network", "sandbox")

# Settings field types (section 1, `settings`).
FIELD_TYPES = ("text", "number", "checkbox", "choice", "secret")

# Sandbox backends (section 7).
RESERVED_BACKENDS = ("apple", "docker", "seatbelt", "auto")
ISOLATIONS = ("vm", "container", "process")

# ---- limits -----------------------------------------------------------------------------------

MAX_LINE = 8 << 20               # bytes in one message line, without its newline
REQUEST_TIMEOUT = 30.0           # seconds the app waits for an answer
BACKEND_GRACE = 30.0             # backend/*: the run's own time limit, plus this
STOP_GRACE = 3.0                 # seconds between shutdown and a kill
LOG_LIMIT = 1 << 20              # bytes of a program's log kept
MAX_OUTPUT = 40_000              # characters of a run's stdout and stderr, each
MAX_PANEL_BYTES = 2 << 20        # a panel's content, as JSON
MAX_PANEL_WIDGETS = 5000
MAX_HEX_BYTES = 64 << 10
MAX_READ_BYTES = 8 << 20         # workspace/read's `limit`
MAX_MESSAGES = 200               # chat/messages' `last`

# Lengths text is cut to (section 1 and section 4).
TITLE_LEN = 60
DESCRIPTION_LEN = 200
INSTRUCTIONS_LEN = 4000
BACKEND_TITLE_LEN = 40
NOTIFY_TITLE_LEN = 60
NOTIFY_TEXT_LEN = 300

# ---- error codes (section 3) ------------------------------------------------------------------

PARSE_ERROR = -32700
INVALID_REQUEST = -32600
METHOD_NOT_FOUND = -32601
INVALID_PARAMS = -32602
INTERNAL_ERROR = -32603
NOT_ALLOWED = -32001
USER_SAID_NO = -32002
NOT_FOUND = -32003
TOO_LARGE = -32004

# ---- names ------------------------------------------------------------------------------------

PLUGIN_ID = re.compile(r"^[a-z0-9][a-z0-9-]{0,38}\.[a-z0-9][a-z0-9-]{0,62}$")
CONTRIBUTION_ID = re.compile(r"^[a-z0-9][a-z0-9-]{0,31}$")
KIND_NAME = re.compile(r"^[a-z][a-z-]{0,31}$")
SEMVER = re.compile(r"^\d+\.\d+\.\d+([-+][0-9A-Za-z.-]+)?$")
FIELD_ID = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_-]{0,63}$")

# The environment a plugin's program gets (section 2), besides its own variables.
SYSTEM_PATH = ("/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin")


def allowed_events(permissions: list[dict] | tuple[dict, ...]) -> set[str]:
    """The events a plugin given these permissions may ask for."""
    kinds = {p.get("kind") for p in permissions if isinstance(p, dict)}
    return {name for name, needs in EVENTS.items() if not needs or needs in kinds}
