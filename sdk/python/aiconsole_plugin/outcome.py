"""Outcomes: what a `command/run` or `file-action/run` handler gives back (section 4).

    from aiconsole_plugin import outcome
    return outcome.draft("Triage main.exe: ...")

Return None (or `outcome.nothing()`) for no outcome. `send` needs the `chat.send`
permission; `draft` and `note` need `chat.write`; `show` needs nothing.
"""
from __future__ import annotations

KEYS = ("send", "draft", "note", "show")


def _one(key: str, text: str) -> dict:
    if not isinstance(text, str):
        raise TypeError(f"outcome.{key}() takes text, not {type(text).__name__}")
    return {key: text}


def send(text: str) -> dict:
    """Sent to the model as your message."""
    return _one("send", text)


def draft(text: str) -> dict:
    """Put in the chat's input box, for you to edit and send."""
    return _one("draft", text)


def note(text: str) -> dict:
    """A note the model sees with your next message."""
    return _one("note", text)


def show(text: str) -> dict:
    """Shown in the chat as the plugin's note; not sent to the model."""
    return _one("show", text)


def nothing() -> dict:
    """No outcome."""
    return {}


def check(value: object) -> dict:
    """The outcome a handler returned, as it is sent (ValueError if it isn't one)."""
    if value is None:
        return {}
    if not isinstance(value, dict):
        raise ValueError(f"a handler returns an outcome (outcome.send() …) or None, not {type(value).__name__}")
    if not value:
        return {}
    if len(value) != 1 or next(iter(value)) not in KEYS or not isinstance(next(iter(value.values())), str):
        raise ValueError(f"an outcome is {{}} or one of {', '.join(KEYS)} with text, not {value!r:.100}")
    return value
