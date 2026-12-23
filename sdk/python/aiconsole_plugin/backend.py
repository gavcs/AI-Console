"""Sandbox backends (docs/plugin-protocol.md section 7): a new place for the code runner's runs.

    class MyBox(Backend):
        def state(self):
            return "ready"
        def run(self, run: RunRequest) -> RunResult:
            ...
    plugin.backend("my-box")(MyBox)

The library answers `backend/state` and `backend/run` with these methods. While a
run is going, `run.output("stdout", text)` sends its output as it comes
(`backend/output`); what was sent that way is left out of the result.

The chat's box (`run.box`) is a folder the backend keeps what installs and `keep`
runs change in; the app's Reset box deletes that folder, so there is no message
for it.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass, field
from typing import Any

from . import spec


@dataclass
class RunRequest:
    """A `backend/run` request: what to run, where, and its limits."""
    backend: str
    language: str = ""
    image: str = ""                  # for a backend that runs Linux images
    program: str = ""
    script: str = ""                 # the script's path, in the workspace
    argv: list[str] = field(default_factory=list)   # instead of `program script`, if not empty
    workspace: str = ""
    writable: list[str] = field(default_factory=list)  # folders it may write besides the workspace
    stdin: str = ""
    network: bool = False
    memory_mb: int = 2048
    timeout: float = 60.0
    as_root: bool = False
    caps: list[str] = field(default_factory=list)
    box: str = ""                    # the chat's box folder
    keep: bool = False               # keep what the run changes in the box
    env: list[str] = field(default_factory=list)    # ["NAME=value"]
    arch: str = ""
    raw: dict[str, Any] = field(default_factory=dict, repr=False)   # the params as sent
    _send: Callable[[str, str], None] | None = field(default=None, repr=False, compare=False)

    @classmethod
    def from_params(cls, params: dict, send: Callable[[str, str], None] | None = None) -> "RunRequest":
        """A request from `backend/run`'s params (TypeError naming a key of the wrong type)."""
        def get(key: str, kind: type | tuple[type, ...], default: Any) -> Any:
            value = params.get(key, default)
            if value is None:
                return default
            if not isinstance(value, kind) or (kind is not bool and isinstance(value, bool)):
                raise TypeError(f"backend/run's {key} has the wrong type ({type(value).__name__})")
            return value

        def strings(key: str) -> list[str]:
            value = get(key, list, [])
            if not all(isinstance(v, str) for v in value):
                raise TypeError(f"backend/run's {key} is a list of text")
            return list(value)

        return cls(backend=get("backend", str, ""), language=get("language", str, ""),
                   image=get("image", str, ""), program=get("program", str, ""), script=get("script", str, ""),
                   argv=strings("argv"), workspace=get("workspace", str, ""), writable=strings("writable"),
                   stdin=get("stdin", str, ""), network=get("network", bool, False),
                   memory_mb=int(get("memory_mb", (int, float), 2048)),
                   timeout=float(get("timeout", (int, float), 60.0)), as_root=get("as_root", bool, False),
                   caps=strings("caps"), box=get("box", str, ""), keep=get("keep", bool, False),
                   env=strings("env"), arch=get("arch", str, ""), raw=dict(params), _send=send)

    def output(self, stream: str, text: str) -> None:
        """Send output while the run goes (`backend/output`). Leave it out of the result."""
        if stream not in ("stdout", "stderr"):
            raise ValueError("stream is stdout or stderr")
        if self._send is not None and text:
            self._send(stream, text)

    def environment(self) -> dict[str, str]:
        """`env` as a dict (entries without `=` are left out)."""
        out = {}
        for entry in self.env:
            name, sep, value = entry.partition("=")
            if sep and name:
                out[name] = value
        return out


@dataclass
class RunResult:
    """The answer to `backend/run`."""
    exit_code: int | None = None
    stdout: str = ""
    stderr: str = ""
    stopped: str = ""                # why a limit stopped it ("time limit (5 s)")
    error: str = ""                  # why it couldn't run at all
    seconds: float = 0.0
    note: str = ""

    def to_json(self) -> dict:
        """As sent: output cut to 40 000 characters each."""
        return {"exit_code": self.exit_code, "stdout": self.stdout[: spec.MAX_OUTPUT],
                "stderr": self.stderr[: spec.MAX_OUTPUT], "stopped": self.stopped, "error": self.error,
                "seconds": round(float(self.seconds), 3), "note": self.note}


@dataclass
class BackendState:
    """The answer to `backend/state`: "ready", or another state and why."""
    state: str = "ready"
    why: str = ""

    def to_json(self) -> dict:
        return {"state": self.state} if self.state == "ready" else {"state": self.state, "why": self.why}


class Backend:
    """A sandbox backend. Override run(); state() says "ready" unless overridden."""

    def state(self) -> BackendState | str:
        """"ready", or a BackendState saying why not."""
        return "ready"

    def run(self, run: RunRequest) -> RunResult:
        raise NotImplementedError("a backend's run() runs the code")
