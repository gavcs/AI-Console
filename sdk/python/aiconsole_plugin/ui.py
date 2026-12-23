"""Builders for a panel's widgets (docs/plugin-protocol.md section 5).

Each function returns the widget as the protocol's JSON (a dict), so a panel's
content is built by nesting calls:

    from aiconsole_plugin import ui
    ui.column(
        ui.text("Functions", style="title"),
        ui.list([ui.item("main", "main", detail="0x401000")], action="open"),
        ui.button("Refresh", action="refresh"))

Keys left at their defaults are left out. `validate()` finds what the app would
refuse or draw as an error, before it is sent.
"""
from __future__ import annotations

import base64
import binascii
import builtins
import json
from collections.abc import Iterable
from typing import Any

from . import spec

Widget = dict[str, Any]


def _put(widget: Widget, **keys: Any) -> Widget:
    """`widget` with each key that isn't None."""
    for key, value in keys.items():
        if value is not None:
            widget[key] = value
    return widget


def _flatten(children: Iterable[Any]) -> builtins.list[Widget]:
    """Children given one by one or in lists; None is left out (handy for `x if cond else None`)."""
    out: builtins.list[Widget] = []
    for child in children:
        if child is None:
            continue
        if isinstance(child, (builtins.list, tuple)):
            out.extend(_flatten(child))
        elif isinstance(child, dict):
            out.append(child)
        else:
            raise TypeError(f"a child is a widget (a dict from aiconsole_plugin.ui), not {type(child).__name__}")
    return out


# ---- layout -----------------------------------------------------------------------------------

def column(*children: Widget | Iterable[Widget] | None) -> Widget:
    """Children one under another."""
    return {"type": "column", "children": _flatten(children)}


def row(*children: Widget | Iterable[Widget] | None) -> Widget:
    """Children side by side."""
    return {"type": "row", "children": _flatten(children)}


def separator() -> Widget:
    """A line between widgets."""
    return {"type": "separator"}


# ---- content ----------------------------------------------------------------------------------

def text(text: str, style: str = "body") -> Widget:
    """Plain text. `style`: body, title, subtle, warning, error or mono."""
    if style not in spec.TEXT_STYLES:
        raise ValueError(f"style {style!r}: one of {', '.join(spec.TEXT_STYLES)}")
    return _put({"type": "text", "text": str(text)}, style=None if style == "body" else style)


def link(text: str, url: str) -> Widget:
    """A link opened (after you say yes) in the browser. https only."""
    if not url.startswith("https://"):
        raise ValueError(f"a link's url is https: {url!r}")
    return {"type": "link", "text": str(text), "url": url}


def code(text: str, language: str | None = None, title: str | None = None) -> Widget:
    """A code view with Copy."""
    return _put({"type": "code", "text": str(text)}, language=language or None, title=title or None)


def hex(data: bytes, offset: int = 0) -> Widget:  # noqa: A001 (the widget's name)
    """A hex view of `data` (at most 64 KB); `offset` is the first byte's, for the left column."""
    if len(data) > spec.MAX_HEX_BYTES:
        raise ValueError(f"a hex view shows at most {spec.MAX_HEX_BYTES} bytes, not {len(data)}")
    return _put({"type": "hex", "base64": base64.b64encode(bytes(data)).decode("ascii")},
                offset=offset or None)


# ---- items ------------------------------------------------------------------------------------

def item(id: str, text: str, detail: str | None = None,  # noqa: A002 (the protocol's key)
         children: Iterable[Widget] | None = None) -> Widget:
    """An item of a list (`detail`: a second line) or a tree (`children`: items under it)."""
    return _put({"id": str(id), "text": str(text)}, detail=detail or None,
                children=None if children is None else builtins.list(children))


def list(items: Iterable[Widget], action: str | None = None,  # noqa: A001 (the widget's name)
         selected: str | None = None) -> Widget:
    """Items (from `item()`). Clicking one sends `action` with the item's id as its value."""
    return _put({"type": "list", "items": builtins.list(items)}, action=action, selected=selected)


def table(columns: Iterable[str], rows: Iterable[Widget | tuple[str, Iterable[Any]]],
          action: str | None = None) -> Widget:
    """A table: `rows` are `table_row()`s, or (id, cells) pairs. Cells are shown as text."""
    out_rows = []
    for r in rows:
        out_rows.append(r if isinstance(r, dict) else table_row(r[0], r[1]))
    return _put({"type": "table", "columns": [str(c) for c in columns], "rows": out_rows}, action=action)


def table_row(id: str, cells: Iterable[Any]) -> Widget:  # noqa: A002 (the protocol's key)
    """A row of a table: its id (the value sent when it is clicked) and its cells."""
    return {"id": str(id), "cells": ["" if c is None else str(c) for c in cells]}


def tree(items: Iterable[Widget], action: str | None = None) -> Widget:
    """Items (from `item()`, with `children`) as a tree."""
    return _put({"type": "tree", "items": builtins.list(items)}, action=action)


# ---- input ------------------------------------------------------------------------------------

def button(text: str, action: str, value: Any = None) -> Widget:
    """A button: clicking it sends `action` with `value`."""
    return _put({"type": "button", "text": str(text), "action": action}, value=value)


def field(id: str, label: str, type: str = "text", *,  # noqa: A002 (the protocol's keys)
          default: Any = None, value: Any = None, choices: Iterable[str] | None = None,
          min: float | None = None, max: float | None = None) -> Widget:  # noqa: A002
    """A form's field (or a `settings` contribution's): text, number, checkbox, choice or secret."""
    if type not in spec.FIELD_TYPES:
        raise ValueError(f"a field's type is one of {', '.join(spec.FIELD_TYPES)}, not {type!r}")
    if type == "choice" and not choices:
        raise ValueError(f"the choice field {id!r} needs its choices")
    return _put({"id": id, "label": str(label), "type": type}, default=default, value=value,
                choices=None if choices is None else [str(c) for c in choices], min=min, max=max)


def form(id: str, fields: Iterable[Widget], submit_text: str, submit_action: str) -> Widget:  # noqa: A002
    """A form: its fields (from `field()`), and the button that sends `submit_action` with the
    fields' values (as the action's `form`)."""
    return {"type": "form", "id": id, "fields": builtins.list(fields),
            "submit": {"text": str(submit_text), "action": submit_action}}


# ---- checking ---------------------------------------------------------------------------------

def count(widget: Widget) -> int:
    """How many widgets there are in `widget`, itself included."""
    children = widget.get("children") if isinstance(widget, dict) else None
    if widget.get("type") in ("column", "row") and isinstance(children, builtins.list):
        return 1 + sum(count(c) for c in children if isinstance(c, dict))
    return 1


def too_large(widget: Any) -> str:
    """Why the app would refuse a panel's content as too large ("" if it wouldn't): over 2 MB
    as JSON, or over 5000 widgets."""
    try:
        size = len(json.dumps(widget, ensure_ascii=False, allow_nan=False).encode("utf-8"))
    except (TypeError, ValueError) as e:
        return f"it can't be sent as JSON: {e}"
    if size > spec.MAX_PANEL_BYTES:
        return f"it is {size} bytes; a panel's content is at most {spec.MAX_PANEL_BYTES}"
    if isinstance(widget, dict) and count(widget) > spec.MAX_PANEL_WIDGETS:
        return f"it has {count(widget)} widgets; a panel has at most {spec.MAX_PANEL_WIDGETS}"
    return ""


def validate(widget: Any) -> builtins.list[str]:
    """What is wrong with a panel's content, in words (empty if nothing): what the app refuses
    (too_large()) and what it would draw as an error or ignore."""
    if why := too_large(widget):
        return [why]
    problems: builtins.list[str] = []
    _check(widget, "content", problems)
    return problems


def _is_text(value: Any) -> bool:
    return isinstance(value, str)


def _check_items(items: Any, where: str, problems: builtins.list[str], nested: bool) -> None:
    if not isinstance(items, builtins.list):
        problems.append(f"{where}: items is a list")
        return
    for i, it in enumerate(items):
        at = f"{where}.items[{i}]"
        if not isinstance(it, dict) or not _is_text(it.get("id")) or not _is_text(it.get("text")):
            problems.append(f"{at}: an item has an id and a text")
            continue
        if "detail" in it and not _is_text(it["detail"]):
            problems.append(f"{at}: detail is text")
        if nested and "children" in it:
            _check_items(it["children"], at, problems, nested=True)


def _check_field(f: Any, where: str, problems: builtins.list[str]) -> None:
    if not isinstance(f, dict) or not _is_text(f.get("id")) or not _is_text(f.get("label")):
        problems.append(f"{where}: a field has an id and a label")
        return
    kind = f.get("type", "text")
    if kind not in spec.FIELD_TYPES:
        problems.append(f"{where}: type {kind!r} isn't one of {', '.join(spec.FIELD_TYPES)}")
    if kind == "choice" and not (isinstance(f.get("choices"), builtins.list) and f["choices"]):
        problems.append(f"{where}: a choice field has choices")


def _check(w: Any, where: str, problems: builtins.list[str]) -> None:
    if not isinstance(w, dict) or not _is_text(w.get("type")):
        problems.append(f"{where}: a widget is an object with a type")
        return
    kind = w["type"]
    where = f"{where}({kind})"
    if kind not in spec.WIDGETS:
        problems.append(f"{where}: unknown widget type (drawn as a line saying so)")
    elif kind in ("column", "row"):
        children = w.get("children", [])
        if not isinstance(children, builtins.list):
            problems.append(f"{where}: children is a list")
        else:
            for i, c in enumerate(children):
                _check(c, f"{where}.children[{i}]", problems)
    elif kind == "text":
        if not _is_text(w.get("text")):
            problems.append(f"{where}: text is text")
        if w.get("style", "body") not in spec.TEXT_STYLES:
            problems.append(f"{where}: style is one of {', '.join(spec.TEXT_STYLES)}")
    elif kind == "link":
        if not _is_text(w.get("text")) or not _is_text(w.get("url")) or not w["url"].startswith("https://"):
            problems.append(f"{where}: a link has text and an https url")
    elif kind == "code":
        if not _is_text(w.get("text")):
            problems.append(f"{where}: text is text")
    elif kind == "hex":
        try:
            data = base64.b64decode(w.get("base64", ""), validate=True)
        except (binascii.Error, TypeError, ValueError):
            problems.append(f"{where}: base64 isn't base64")
        else:
            if len(data) > spec.MAX_HEX_BYTES:
                problems.append(f"{where}: at most {spec.MAX_HEX_BYTES} bytes, not {len(data)}")
        if not isinstance(w.get("offset", 0), int):
            problems.append(f"{where}: offset is a number")
    elif kind == "list":
        _check_items(w.get("items"), where, problems, nested=False)
    elif kind == "tree":
        _check_items(w.get("items"), where, problems, nested=True)
    elif kind == "table":
        columns = w.get("columns")
        if not isinstance(columns, builtins.list) or not all(_is_text(c) for c in columns):
            problems.append(f"{where}: columns is a list of text")
            columns = []
        rows = w.get("rows")
        if not isinstance(rows, builtins.list):
            problems.append(f"{where}: rows is a list")
        else:
            for i, r in enumerate(rows):
                if (not isinstance(r, dict) or not _is_text(r.get("id")) or not isinstance(r.get("cells"), builtins.list)
                        or not all(_is_text(c) for c in r["cells"])):
                    problems.append(f"{where}.rows[{i}]: a row has an id and cells of text")
                elif len(r["cells"]) != len(columns):
                    problems.append(f"{where}.rows[{i}]: {len(r['cells'])} cells for {len(columns)} columns")
    elif kind == "button":
        if not _is_text(w.get("text")) or not _is_text(w.get("action")):
            problems.append(f"{where}: a button has text and an action")
    elif kind == "form":
        if not _is_text(w.get("id")):
            problems.append(f"{where}: a form has an id")
        fields = w.get("fields")
        if not isinstance(fields, builtins.list):
            problems.append(f"{where}: fields is a list")
        else:
            for i, f in enumerate(fields):
                _check_field(f, f"{where}.fields[{i}]", problems)
        submit = w.get("submit")
        if not isinstance(submit, dict) or not _is_text(submit.get("text")) or not _is_text(submit.get("action")):
            problems.append(f"{where}: submit has text and an action")
    if kind in ("list", "table", "tree") and "action" in w and not _is_text(w["action"]):
        problems.append(f"{where}: action is text")
