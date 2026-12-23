"""Checking a plugin.json as the app does (include/Plugins.h, parseManifest), for API 0.2.

    report = check_folder("path/to/plugin")
    report.ok, report.errors, report.skipped, report.warnings

An **error** means the app refuses the plugin. A **skipped** contribution is one
the app leaves out (an unknown kind, a newer version than it has, one that can't
be used), with the rest of the plugin still working, unless it is `required`.
A **warning** is something the app accepts but probably isn't what you meant
(text that will be cut, an unknown permission).

The app stops at the first error; this goes on and lists every one.
"""
from __future__ import annotations

import json
import os
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from . import spec

_EXTENSION = re.compile(r"^[a-z0-9][a-z0-9_+-]{0,15}$")
_MAGIC = re.compile(r"^(?:[0-9a-f]{2}){1,16}$")
_TOOL = re.compile(r"^[A-Za-z0-9_.*-]{1,128}$")


@dataclass
class Report:
    """What checking a manifest found."""
    manifest: dict | None = None
    errors: list[str] = field(default_factory=list)
    skipped: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    contributions: list[dict] = field(default_factory=list)   # the ones the app takes

    @property
    def ok(self) -> bool:
        return not self.errors

    def of(self, kind: str) -> list[dict]:
        """The contributions of one kind that the app takes."""
        return [c for c in self.contributions if c.get("kind") == kind]


def load(folder: str | os.PathLike) -> dict:
    """The plugin.json in `folder` as a dict (OSError or ValueError if it can't be read)."""
    data = json.loads((Path(folder) / "plugin.json").read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("plugin.json is not a JSON object")
    return data


def check_folder(folder: str | os.PathLike, app_version: str | None = None) -> Report:
    """Check the plugin in `folder`: its plugin.json, and that its program's file is there."""
    path = Path(folder) / "plugin.json"
    try:
        raw = path.read_bytes()
    except OSError:
        return Report(errors=[f"there is no plugin.json in {folder}"])
    return check(raw, folder=Path(folder), app_version=app_version)


def compare_versions(a: str, b: str) -> int:
    """-1, 0 or 1, comparing "1.2.3" versions (anything after - or + is left out), as the app does."""
    def parts(v: str) -> list[int]:
        out = []
        for p in re.split(r"[-+]", v, maxsplit=1)[0].split("."):
            out.append(int(p) if p.isdigit() else 0)
        return (out + [0, 0, 0])[:3]
    x, y = parts(a), parts(b)
    return (x > y) - (x < y)


def _text(o: dict, key: str) -> str:
    value = o.get(key)
    return value.strip() if isinstance(value, str) else ""


def _long(report: Report, what: str, value: Any, limit: int) -> None:
    if isinstance(value, str) and len(value) > limit:
        report.warnings.append(f"{what} is {len(value)} characters: it is cut to {limit}")


def check(raw: bytes | str | dict, *, folder: Path | None = None, app_version: str | None = None) -> Report:
    """Check a manifest (its bytes, or already read). `folder`: where the plugin is, to check
    its program's file. `app_version`: also check its `app` (">=0.3.0") against this version."""
    report = Report()
    if isinstance(raw, dict):
        o = raw
    else:
        try:
            o = json.loads(raw)
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            report.errors.append(f"plugin.json is not a JSON object: {e}")
            return report
        if not isinstance(o, dict):
            report.errors.append("plugin.json is not a JSON object")
            return report
    report.manifest = o
    if o.get("manifest") != spec.MANIFEST_FORMAT:
        report.errors.append(f"plugin.json is in format {o.get('manifest')}; the app reads format 1")
        return report

    plugin_id = _text(o, "id")
    if not spec.PLUGIN_ID.match(plugin_id):
        report.errors.append(f"its id ({plugin_id}) must be owner.name, in lowercase letters, digits and -")
    missing = [k for k in ("name", "description", "author", "license") if not _text(o, k)]
    if missing:
        report.errors.append(f"it needs a name, a description, an author and a license (missing: {', '.join(missing)})")
    if not spec.SEMVER.match(_text(o, "version")):
        report.errors.append(f"its version ({_text(o, 'version')}) must be like 1.2.3")
    if not _text(o, "source").startswith("https://"):
        report.errors.append("its source must be the https address where its code can be read")
    api = _text(o, "api")
    if api not in spec.APIS:
        report.errors.append(f"it is written for plugin API {api or '(none)'}; the app has {', '.join(spec.APIS)}")
    needs = _text(o, "app")
    if needs.startswith(">=") and app_version and compare_versions(app_version, needs[2:].strip()) < 0:
        report.errors.append(f"it needs AI Console {needs[2:].strip()} or later; this is {app_version}")
    for key, limit in (("name", 60), ("description", 300), ("author", 60)):
        _long(report, f"its {key}", o.get(key), limit)

    program = o.get("program")
    has_program = False
    if program is not None:
        has_program = _check_program(report, program, api, folder)
    _check_permissions(report, o.get("permissions"))
    warnings = o.get("warnings", [])
    if not isinstance(warnings, list) or not all(isinstance(w, str) for w in warnings):
        report.warnings.append("warnings is a list of text: it is left out")

    contributes = o.get("contributes")
    if not isinstance(contributes, list) or not contributes:
        report.errors.append("it contributes nothing")
        return report
    seen: set[str] = set()
    settings_seen = False
    for entry in contributes:
        if not isinstance(entry, dict):
            report.errors.append(f"a contribution is an object: {json.dumps(entry)[:80]}")
            continue
        kind, cid = entry.get("kind"), entry.get("id")
        version = entry.get("version", 1)
        if (not isinstance(kind, str) or not spec.KIND_NAME.match(kind) or not isinstance(cid, str)
                or not spec.CONTRIBUTION_ID.match(cid) or not isinstance(version, int) or isinstance(version, bool)
                or version < 1):
            report.errors.append("a contribution needs a kind, a version and an id (lowercase letters, digits "
                                 f"and -): {json.dumps(entry)[:80]}")
            continue
        key = f"{kind}:{cid}"
        if key in seen:
            report.errors.append(f"it has two {kind} contributions called {cid}")
            continue
        seen.add(key)
        if kind == "settings":
            if settings_seen:
                report.errors.append("it has two settings contributions: a plugin has one")
                continue
            settings_seen = True
        why = _contribution_problem(entry, kind, version, api, has_program, report)
        if not why:
            report.contributions.append(entry)
        elif entry.get("required") is True:
            report.errors.append(f"its {kind} {cid} is required, but {why}")
        else:
            report.skipped.append(f"{kind} {cid}: {why}")
    return report


def _check_program(report: Report, program: Any, api: str, folder: Path | None) -> bool:
    """Whether `program` is one the app can start (errors said in `report`)."""
    if not isinstance(program, dict) or not isinstance(program.get("command"), str) or not program["command"].strip():
        report.errors.append('its program needs a command: {"command": "python3", "args": [...]}')
        return False
    args = program.get("args", [])
    if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
        report.errors.append("its program's args are a list of text")
        return False
    if api == "0.1":
        report.warnings.append('it has a program, which needs "api": "0.2": an app runs it only for API 0.2')
    command = program["command"].strip()
    if command == "python3" or folder is None:
        return True
    expanded = command.replace("${PLUGIN_DIR}", str(folder))
    if "${" in expanded:
        return True                                  # it depends on where it is installed
    path = Path(expanded) if os.path.isabs(expanded) else folder / expanded
    if not os.path.isabs(expanded):
        inside = os.path.realpath(path)
        if not (inside + os.sep).startswith(os.path.realpath(folder) + os.sep):
            report.errors.append(f"its program {command} is outside the plugin's folder")
            return False
    if not path.is_file():
        report.errors.append(f"its program {command} is not there ({path})")
        return False
    if not os.access(path, os.X_OK):
        report.errors.append(f"its program {command} can't be run (it isn't executable)")
        return False
    return True


def _check_permissions(report: Report, permissions: Any) -> None:
    if permissions is None:
        return
    if not isinstance(permissions, list):
        report.errors.append("its permissions are a list")
        return
    for p in permissions:
        if not isinstance(p, dict) or not isinstance(p.get("kind"), str) or not p["kind"]:
            report.warnings.append(f"a permission without a kind is left out: {json.dumps(p)[:80]}")
            continue
        if p["kind"] not in spec.PERMISSIONS:
            report.warnings.append(f"the permission {p['kind']} isn't known to the app (shown as such)")
        elif p["kind"] == "app" and (not isinstance(p.get("id"), str) or not p["id"]):
            report.warnings.append("an app permission needs an id, the name it is asked for by")


def _contribution_problem(c: dict, kind: str, version: int, api: str, has_program: bool, report: Report) -> str:
    """Why the app can't take a contribution ("" if it can). Warnings go in `report`."""
    if kind not in spec.KINDS:
        return f"{kind} isn't supported by this version of AI Console" if kind in spec.LATER_KINDS \
            else f"this app doesn't know the kind {kind}"
    if kind in spec.KINDS_0_2 and api == "0.1":
        return f'{kind} needs plugin API 0.2 ("api": "0.2")'
    if version > spec.KINDS[kind]:
        return f"needs {kind} v{version}; this app has v{spec.KINDS[kind]}"
    cid = c["id"]
    where = f"{kind} {cid}"

    if kind == "tool-server":
        s = c.get("server") if isinstance(c.get("server"), dict) else {}
        if not s.get("command") and not s.get("locations") and not s.get("url"):
            return "its server needs a command, a url or locations"
    elif kind == "system":
        s = c.get("system") if isinstance(c.get("system"), dict) else {}
        if not s.get("image") or not s.get("manager"):
            return "its system needs an image and a manager"
    elif kind == "switch":
        if not _text(c, "name"):
            return "a switch needs a name (what it allows)"
    elif kind in ("command", "file-action"):
        if not _text(c, "title"):
            return "it needs a title"
        _long(report, f"{where}'s title", c.get("title"), spec.TITLE_LEN)
        _long(report, f"{where}'s description", c.get("description"), spec.DESCRIPTION_LEN)
        has_prompt = isinstance(c.get("prompt"), str) and bool(c["prompt"].strip())
        runs = c.get("run") is True
        if has_prompt == runs:
            return "it has a prompt or run, not both" if runs else "it needs a prompt or \"run\": true"
        if runs and not has_program:
            return "a run needs the plugin's program, and it has none"
        if kind == "command":
            slash = c.get("slash", cid)
            if not isinstance(slash, str) or not spec.CONTRIBUTION_ID.match(slash):
                return "its slash is lowercase letters, digits and -"
        else:
            match = c.get("match") if isinstance(c.get("match"), dict) else {}
            extensions, magic = match.get("extensions", []), match.get("magic", [])
            if not isinstance(extensions, list) or not all(isinstance(e, str) and _EXTENSION.match(e) for e in extensions):
                return "match.extensions are lowercase, without the dot"
            if not isinstance(magic, list) or not all(isinstance(m, str) and _MAGIC.match(m) for m in magic):
                return "match.magic are hex prefixes (lowercase, at most 16 bytes)"
            if not extensions and not magic:
                return "it needs match.extensions or match.magic"
    elif kind == "chat-preset":
        if not _text(c, "title"):
            return "it needs a title"
        _long(report, f"{where}'s title", c.get("title"), spec.TITLE_LEN)
        _long(report, f"{where}'s instructions", c.get("instructions"), spec.INSTRUCTIONS_LEN)
        servers = c.get("servers", [])
        if not isinstance(servers, list) or not all(isinstance(s, str) for s in servers):
            return "its servers are a list of names"
        if "run_code" in c and not isinstance(c["run_code"], bool):
            return "run_code is true or false"
    elif kind == "panel":
        if not _text(c, "title"):
            return "it needs a title"
        _long(report, f"{where}'s title", c.get("title"), spec.TITLE_LEN)
        if not has_program:
            return "a panel needs the plugin's program, and it has none"
    elif kind == "card":
        if not isinstance(c.get("tool"), str) or not _TOOL.match(c["tool"]):
            return "it needs the tool's full name (server__tool), or a pattern with *"
        if c.get("show") not in ("code", "markdown", "text"):
            return "its show is code, markdown or text"
    elif kind == "settings":
        return _settings_problem(c)
    elif kind == "sandbox-backend":
        if cid in spec.RESERVED_BACKENDS:
            return f"its id {cid} is one of the app's own sandboxes"
        if not _text(c, "title"):
            return "it needs a title"
        _long(report, f"{where}'s title", c.get("title"), spec.BACKEND_TITLE_LEN)
        _long(report, f"{where}'s name", c.get("name"), spec.BACKEND_TITLE_LEN)
        if c.get("isolation") not in spec.ISOLATIONS:
            return f"its isolation is one of {', '.join(spec.ISOLATIONS)}"
        for key in ("linux", "intel"):
            if key in c and not isinstance(c[key], bool):
                return f"{key} is true or false"
        languages = c.get("languages", [])
        if not isinstance(languages, list) or not all(isinstance(lang, str) and lang for lang in languages):
            return "its languages are a list of names"
        if not c.get("linux") and not languages:
            return "a backend that doesn't run Linux images needs its languages"
        if not has_program:
            return "a sandbox backend needs the plugin's program, and it has none"
    return ""


def _settings_problem(c: dict) -> str:
    fields = c.get("fields")
    if not isinstance(fields, list) or not fields:
        return "it needs its fields"
    ids: set[str] = set()
    for f in fields:
        if not isinstance(f, dict) or not isinstance(f.get("id"), str) or not spec.FIELD_ID.match(f["id"]):
            return f"a field needs an id: {json.dumps(f)[:80]}"
        fid, kind = f["id"], f.get("type", "text")
        if fid in ids:
            return f"it has two fields called {fid}"
        ids.add(fid)
        if not _text(f, "label"):
            return f"the field {fid} needs a label"
        if kind not in spec.FIELD_TYPES:
            return f"the field {fid}'s type is one of {', '.join(spec.FIELD_TYPES)}"
        default = f.get("default")
        if kind == "choice":
            choices = f.get("choices")
            if not isinstance(choices, list) or not choices or not all(isinstance(x, str) for x in choices):
                return f"the choice field {fid} needs its choices"
            if default is not None and default not in choices:
                return f"the field {fid}'s default is not one of its choices"
        elif kind == "number":
            for key in ("default", "min", "max"):
                value = f.get(key)
                if value is not None and (not isinstance(value, (int, float)) or isinstance(value, bool)):
                    return f"the field {fid}'s {key} is a number"
            if f.get("min") is not None and f.get("max") is not None and f["min"] > f["max"]:
                return f"the field {fid}'s min is more than its max"
        elif kind == "checkbox":
            if default is not None and not isinstance(default, bool):
                return f"the field {fid}'s default is true or false"
        elif default is not None and not isinstance(default, str):
            return f"the field {fid}'s default is text"
    return ""


def settings_defaults(manifest: dict) -> dict:
    """The default value of each field of the plugin's settings contribution."""
    for c in manifest.get("contributes", []) if isinstance(manifest.get("contributes"), list) else []:
        if isinstance(c, dict) and c.get("kind") == "settings" and isinstance(c.get("fields"), list):
            return {f["id"]: f.get("default") for f in c["fields"]
                    if isinstance(f, dict) and isinstance(f.get("id"), str) and "default" in f}
    return {}


def contributions(manifest: dict, kind: str) -> list[dict]:
    """The manifest's contributions of one kind, as written (unchecked)."""
    items = manifest.get("contributes")
    return [c for c in items if isinstance(c, dict) and c.get("kind") == kind] if isinstance(items, list) else []
