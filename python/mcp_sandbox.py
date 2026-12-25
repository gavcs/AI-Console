#!/usr/bin/env python3
"""Code runner MCP server (stdio): runs a model's code in a sandbox, after you say yes.

Tools: run_code, run_shell, install_tools, start_job / job_output / stop_job / list_jobs,
list_files, read_file, recent_runs. Jobs run in the background, each in a sandbox of
its own; their output and state are in sandbox_jobs/ next to the workspace (<id>.out,
<id>.json), where the app's Stop button leaves <id>.stop. The code runs in the chat's own
workspace folder, inside macOS's Seatbelt sandbox (see sandbox.py): no
network, nothing of yours readable, writes only to the workspace.

Every run asks you first, in the chat. The server writes the request to the
approvals folder and waits for the app to write the answer next to it:

  <approvals>/<id>.json          the request (what would run, and with what access)
  <approvals>/<id>.answer.json   {"decision": "allow" | "deny", "always": bool}

The request carries "permissions": every thing the run asks for, one line each
(sandbox, network, who it runs as and with which powers, your files, limits),
so the user sees all of it before saying yes. The run then gets exactly that.

The chat's approval mode is kept in --allow-file, which the app writes and this
server only reads:
  {"mode": "like", "granted": {"network": bool, "root": bool, "powers": [...]}}
      "Always for this chat": runs that ask for no more than what was granted
      go ahead without asking (the old {"runs": true} means this, granting nothing);
  {"mode": "all"}  "Allow all": every run goes ahead without asking.
Either way two kinds of run always ask: one that wants a folder of yours, and
root (or powers, which are root there) in Docker.

A run may name a Linux system (sandbox_systems.json: Kali, Ubuntu, Alpine ...; list_systems),
whose image every run, shell, job and install then uses, each with a box of its own. If the
user set one for the chat (--system-file, {"system": "<id>"}, which the app writes), every
run uses it and a request naming another is refused. --systems adds the user's own.

Emulation is opt-in (--extras, from Settings › Sandbox): intel (Intel programs through
Rosetta, and the systems that are Intel only), cpus (installing emulators for other CPUs:
qemu-user, box64, FEX) and windows (installing Wine, and the systems that need it). A run
or install that needs one that is off is refused, saying where the user turns it on.

install_tools asks too (a request with "kind": "install"), and only Allow all
lets one go ahead without asking. It installs into the chat's box (--box, by
default "box" next to the workspace): as root and with the network, for the
install only. Runs after it find what it installed, each still with only
what it was allowed.

Once an approved run is done, its report is also written next to its request
(<id>.result.json), so the chat shows it even if the model stopped waiting for
it; recent_runs gives the model the runs of this server it may have missed.
With --http PORT it serves MCP over HTTP on 127.0.0.1 (at --path) instead of
stdio: a Codex chat keeps it for the whole chat, so that a run allowed after
Codex ended its reply still runs.

The same server is handed to a chat's workers, so a worker's runs ask in
the chat too.
"""
from __future__ import annotations

import argparse
import contextlib
import atexit
import collections
import json
import re
import os
import signal
import threading
import time
import uuid
from pathlib import Path

from mcp.server.fastmcp import FastMCP, Image

import display as vdisplay  # noqa: E402
import netscope  # noqa: E402
import sandbox

APPROVAL_WAIT = 15 * 60          # seconds a request waits for an answer
CODE_SHOWN = 20_000              # characters of the code put in the request

WORKSPACE = Path.home() / ".ai-console-sandbox"
APPROVALS: Path | None = None
ALLOW_FILE: Path | None = None
SYSTEM_FILE: Path | None = None    # the chat's system, if the user set one (the app writes it)
WHO = ""                          # who asks, shown with the request (a worker's name)
BOX = ""                          # the chat's box (what installs put in the system), see sandbox.py
NETWORK_LOG = ""                  # every connection a run with a network scope made (netscope.py)
OWNER_PID = 0                     # QwO itself: background jobs end with it, not with this server
STARTED = time.time()
JOBS_DIR = ""                     # where jobs' output and state go (next to the workspace)
JOBS: dict[str, "sandbox.Job"] = {}
_jobs_lock = threading.Lock()
_reset_seen = 0.0                 # the last box reset this server told the model about
BACKEND = "auto"                  # auto | apple | docker | seatbelt (sandbox.py choose())
_pending: set[Path] = set()
PARENT = os.getppid()             # whoever started it: if it is gone, nobody waits for an answer
RECENT: collections.deque = collections.deque(maxlen=20)   # the last runs' reports (recent_runs)
_recent_lock = threading.Lock()

mcp = FastMCP("sandbox", log_level="WARNING", instructions=(
    "Runs code in a sandbox on the user's Mac (a small Linux virtual machine of its own where the Mac "
    "can, else a Docker container when Docker is running, else macOS's Seatbelt), in this chat's workspace folder: no network, no access to the user's files, writes only to the workspace (files stay there between runs). The user approves "
    "each run in the chat and sees everything it asks for, so say in `purpose` what the run is for. "
    "Ask for network, a folder, root or powers only when the task needs it, and say why in `purpose`. "
    "When a run needs the internet, name the hosts it needs in `hosts` (e.g. [\"pypi.org\", \"*.pythonhosted.org\"]) "
    "rather than network=true: it then reaches only those, through a proxy (HTTP and HTTPS; programs that ignore "
    "HTTP_PROXY get nothing), and the report says where it went. "
    "By default a run is your user with no special powers; `powers` gives only what a tool needs "
    "(net_raw for ping or nmap SYN scans, net_admin, ptrace for gdb or strace, net_bind_service), "
    "and `root` gives root. Those need an Apple container or Docker, not Seatbelt. "
    "When a task needs a tool the image lacks (nmap, binwalk, a Python or npm package), ask for it with "
    "install_tools: the user approves it, and it stays in this chat's box for later runs (python, bash and "
    "sh share one box; javascript has its own). Don't try to download tools from inside run_code. "
    "Runs use a standard Debian image with the run's language ready, unless you name a `system` "
    "(list_systems: Kali Linux, Ubuntu, Alpine, Fedora ...), which every run, shell, job and install then "
    "uses; each system has its own box, so install into the one you will run in. The user may set one "
    "system for the chat: then every run uses it. "
    "Emulation is opt-in: Intel programs, other CPUs' programs and Windows programs each work only once "
    "the user turns them on in the app's Settings (list_systems says which are on). "
    "Programs for other CPUs: `arch: \"x86_64\"` runs the system's Intel variant through Rosetta (an Intel "
    "binary, an x86-only tool; slower, with a box of its own); for ARM 32-bit, MIPS, RISC-V or PowerPC "
    "programs, install qemu-user (apt) and run them with qemu-<cpu> (e.g. qemu-mipsel ./a.out, with -L and "
    "the cross libc, e.g. libc6-mipsel-cross, if they are not static). "
    "Windows programs: the `windows` system (Wine, 64-bit console programs only): install wine there once "
    "(install_tools system=windows manager=pacman packages=[\"wine\"]), then run_shell `wine program.exe` "
    "with system=windows. "
    "For step-by-step work use run_shell: each command starts in the folder the last one ended in, with "
    "the variables it exported. For something long (a listener, a scan) use start_job, then job_output "
    "to see how it is going, and stop_job when done. The user has no way to run code in this sandbox themselves: when they ask "
    "for something to run, test or try in it, run it with run_code (they will see it and approve it) "
    "instead of handing them the code. Always wait for run_code to return before you end your reply: the "
    "user may take a while to approve it. If a run's result never reached you, recent_runs has it."))


def _write_json(path: Path, obj) -> None:
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    os.replace(tmp, path)


def allow_mode() -> dict:
    """The chat's approval mode (--allow-file): {"mode": "ask" | "like" | "all" | "danger", "granted": {...}}.
    "danger" (the app's "danger mode :P"): nothing asks, not even a run that wants one of your folders
    or root in Docker."""
    try:
        a = json.loads(ALLOW_FILE.read_text(encoding="utf-8")) if ALLOW_FILE else {}
    except (OSError, ValueError):
        a = {}
    if not isinstance(a, dict):
        a = {}
    mode = a.get("mode") or ("like" if a.get("runs") else "ask")
    g = a.get("granted") if isinstance(a.get("granted"), dict) else {}
    return {"mode": mode if mode in ("ask", "like", "all", "danger") else "ask",
            "granted": {"network": bool(g.get("network")), "root": bool(g.get("root")),
                        "powers": [str(x) for x in g.get("powers") or [] if isinstance(x, str)],
                        "hosts": [str(x) for x in g.get("hosts") or [] if isinstance(x, str)]}}


def chat_system() -> tuple[bool, "sandbox.System | None"]:
    """(whether the user set this chat's system, the system: None for standard). --system-file:
    {"system": "<id>"}; absent or empty: the model chooses."""
    try:
        sid = str(json.loads(SYSTEM_FILE.read_text(encoding="utf-8")).get("system") or "") if SYSTEM_FILE else ""
    except (OSError, ValueError, AttributeError):
        sid = ""
    if not sid:
        return False, None
    found, why = sandbox.find_system(sid)
    return (True, found) if not why else (False, None)


def pick_system(asked: str) -> tuple[bool, "sandbox.System | None", str]:
    """The system a request runs in: (set for the chat?, the system, why it can't ("" if it can))."""
    fixed, chosen = chat_system()
    asked = (asked or "").strip()
    if fixed:
        found, why = sandbox.find_system(asked)
        if asked and (why or found != chosen):
            name = chosen.name if chosen else "the standard images"
            return True, chosen, (f"the user set this chat's system to {name}: leave `system` out "
                                  f"(or name {chosen.id if chosen else sandbox.STANDARD})")
        return True, chosen, ""
    found, why = sandbox.find_system(asked)
    return False, found, why


def pick(system: str, arch: str) -> tuple[bool, "sandbox.System | None", str, str]:
    """pick_system() and the CPU: (set for the chat?, system, arch, why it can't ("" if it can))."""
    fixed, chosen, why = pick_system(system)
    if why:
        return fixed, chosen, sandbox.NATIVE, why
    arch, why = sandbox.pick_arch(arch, chosen)
    return fixed, chosen, arch, why or sandbox.run_extras_refused(chosen, arch)


def missing(chosen: "sandbox.System | None") -> str:
    """Why a run in `chosen` can't go yet: what it needs and how to get it ("" if nothing)."""
    if chosen is None or not chosen.needs:
        return ""
    try:
        done = json.loads((Path(BOX) / "installed.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        done = []
    have = {p for d in done if isinstance(d, dict) and d.get("system") == chosen.id for p in d.get("packages", [])}
    lack = [n for n in chosen.needs if n not in have]
    if not lack:
        return ""
    return (f"{chosen.name} needs {', '.join(lack)} installed in this chat's box first: ask with install_tools("
            f"system=\"{chosen.id}\", manager=\"{chosen.manager}\", packages={json.dumps(lack)}), then run again")


def always_asks(request: dict) -> str:
    """Why this run asks whatever the chat's mode is ("" if the mode decides)."""
    if request.get("folder"):
        return "it wants one of your folders"
    b = sandbox.BACKENDS.get(request.get("use") or "")
    if b and b.root_warning and (request.get("root") or request.get("powers")):
        return f"it wants root in {b.title}"
    return ""


def pre_allowed(request: dict) -> str:
    """How the chat's mode lets this run go ahead without asking ("" if it has to ask)."""
    m = allow_mode()
    if m["mode"] == "danger":
        return "allowed: danger mode is on for this chat"
    if always_asks(request):
        return ""
    if m["mode"] == "all":
        return "allowed: Allow all is on for this chat"
    if request.get("kind") == "install":
        return ""                         # only Allow all: each install is a new thing
    if m["mode"] == "like":
        g = m["granted"]
        if ((not request.get("network") or g["network"]) and (not request.get("root") or g["root"])
                and set(request.get("powers") or []) <= set(g["powers"]) and hosts_granted(request, g)):
            return "allowed for this chat"
    return ""


def hosts_granted(request: dict, granted: dict) -> bool:
    """Whether the hosts a run asks for are within what was allowed for this chat."""
    want = request.get("hosts") or []
    if not want or granted.get("network"):
        return True
    try:
        return netscope.Scope.parse(granted.get("hosts") or []).covers(netscope.Scope.parse(want))
    except ValueError:
        return False


def scope_asked(network, hosts, use: str) -> tuple[bool, list[str], str]:
    """(network everywhere?, the scope's hosts, why it can't run ("" if it can)). Hosts win over
    network=true: the narrower ask."""
    if isinstance(hosts, str):
        hosts = hosts.replace(",", " ").split()
    if not hosts:
        return bool(network), [], ""
    scope, why = sandbox.scope_for(False, hosts)
    if why:
        return False, [], why
    if scope is None:
        return False, [], ""
    b = sandbox.BACKENDS.get(use)
    if b is not None and not b.scoped:
        return False, [], (f"a network scope (hosts) isn't available in {b.title} yet: ask for network=true "
                           f"(everywhere) instead, or for no network")
    return False, scope.texts(), ""


def _cleanup():
    # Jobs end with the server (the chat's agent), unless QwO said who owns them: then they end with
    # QwO itself (their helper watches it), so that a GUI program stays up between Codex's
    # messages (Codex ends its servers after each), and the next server looks after them.
    for job in list(JOBS.values()) if not OWNER_PID else []:
        with contextlib.suppress(Exception):
            sandbox.stop_job(job, "the chat's agent stopped")
            sandbox.finish_job(job)
    for b in list(sandbox.BACKENDS.values()):  # plugins' sandboxes: their programs go too
        if isinstance(b, sandbox.PluginBackend):
            b.close()
    for p in list(_pending):
        for f in (p, p.with_name(p.stem + ".answer.json")):
            try:
                f.unlink()
            except OSError:
                pass


atexit.register(_cleanup)


def ask(request: dict) -> tuple[bool, str, str]:
    """Ask the user about a run. Returns (allowed, how it was decided, the request's id or "")."""
    if how := pre_allowed(request):
        return True, how, ""
    if APPROVALS is None:
        return False, "nobody can approve runs here", ""
    APPROVALS.mkdir(parents=True, exist_ok=True)
    rid = time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:8]
    path = APPROVALS / f"{rid}.json"
    answer = APPROVALS / f"{rid}.answer.json"
    request = dict(request, id=rid, pid=os.getpid(), created=time.time(), who=WHO,
                   can_always=not always_asks(request) and request.get("kind") != "install",
                   always_asks=always_asks(request),
                   sandbox=request.get("sandbox") or sandbox.kind(BACKEND, request.get("language", "")),
                   workspace=str(WORKSPACE))
    _pending.add(path)
    _write_json(path, request)
    try:
        deadline = time.monotonic() + APPROVAL_WAIT
        while time.monotonic() < deadline:
            if answer.exists():
                try:
                    a = json.loads(answer.read_text(encoding="utf-8"))
                except (OSError, ValueError):
                    time.sleep(0.1)          # being written
                    continue
                if a.get("decision") == "allow":
                    how = {"all": "allowed: Allow all is on for this chat", True: "allowed for this chat"}
                    return True, how.get(a.get("always"), "allowed once"), rid
                why = str(a.get("note") or "").strip()
                return False, "the user said no" + (f": {why}" if why else ""), rid
            if not path.exists():            # the app took it back (the chat was stopped)
                return False, "the request was withdrawn", rid
            if os.getppid() != PARENT:       # its client is gone (a worker that was stopped, say)
                return False, "nobody waits for this run any more", rid
            time.sleep(0.2)
        return False, f"nobody answered within {APPROVAL_WAIT // 60} minutes", rid
    finally:
        _pending.discard(path)
        for f in (path, answer):
            try:
                f.unlink()
            except OSError:
                pass


def _inside(rel: str) -> Path:
    root = WORKSPACE.resolve()
    p = (root / rel).resolve()
    if p != root and root not in p.parents:
        raise ValueError("that path is outside the workspace")
    return p


@mcp.tool()
def run_code(language: str, code: str, purpose: str = "", files: dict[str, str] | None = None,
             stdin: str = "", timeout_seconds: int = sandbox.DEFAULT_TIMEOUT, network: bool = False,
             folder: str = "", root: bool = False, powers: list[str] | None = None, system: str = "",
             arch: str = "", hosts: list[str] | None = None) -> str:
    """Run a program in the sandbox, once the user approves it. Returns its output and exit code.

    language: python, bash, sh, zsh, javascript (Node), ruby or perl (what this Mac has).
    code: the program. It is saved in the workspace as main.<ext> and run from there.
    purpose: one line for the user: what this run is for.
    files: other files to put in the workspace first, {"name": "text"}.
    stdin: text for the program's standard input.
    timeout_seconds: stop it after this long (at most 600).
    network: true only if the run must reach the internet anywhere (the user is always asked).
    hosts: instead of network, only these hosts, e.g. ["pypi.org", "*.pythonhosted.org", "github.com:22",
        "10.0.0.0/24"] (*.name is the name and everything under it; ports 80 and 443 unless named).
        Everything else is refused and every connection is logged. Prefer it to network=true.
    folder: a folder of the user's that the run may read and change (the user is always asked).
    root: true only if the run must be root in the box (e.g. to install packages).
    powers: special powers it needs as your user, only these: net_raw (raw sockets: ping, nmap
        SYN scans), net_admin (the box's own network), ptrace (gdb attaching, strace),
        net_bind_service (ports below 1024). In Docker these make the run root.
    system: a Linux system to run in (list_systems), e.g. kali; leave it out for the standard image.
        The language's program must be in it (a system starts small: install python3 first).
    arch: x86_64 to run the system's Intel variant (through Rosetta: Intel binaries, x86-only
        tools), with a box of its own; leave it out for this Mac's own (arm64).
    """
    return _run(language, code, purpose, files=files, stdin=stdin, timeout_seconds=timeout_seconds,
                network=network, folder=folder, root=root, powers=powers, system=system, arch=arch, hosts=hosts)


@mcp.tool()
def run_shell(command: str, purpose: str = "", timeout_seconds: int = sandbox.DEFAULT_TIMEOUT,
              network: bool = False, folder: str = "", root: bool = False, powers: list[str] | None = None,
              system: str = "", arch: str = "", hosts: list[str] | None = None) -> str:
    """Run a bash command (sh in a system without bash) in this chat's shell, once the user approves it: it starts in the folder
    the last one ended in, with the variables it exported (use `export`), so you can work step by
    step (cd into a folder, set a variable, run a tool you installed). Each command still runs in
    a sandbox of its own, with only what it is allowed; background processes end with it (use
    start_job for long ones). Same options as run_code, system, arch and hosts included.
    """
    cwd = sandbox.shell_cwd(str(WORKSPACE))
    fixed, chosen, why = pick_system(system)
    return _run(sandbox.shell_language(chosen) if not why else "bash", sandbox.shell_script(command, system=chosen),
                purpose,
                timeout_seconds=timeout_seconds, network=network, folder=folder, root=root, powers=powers,
                shown=command, kind="shell", cwd=cwd, system=system, arch=arch, hosts=hosts)


def _run(language: str, code: str, purpose: str = "", *, files: dict[str, str] | None = None, stdin: str = "",
         timeout_seconds: int = sandbox.DEFAULT_TIMEOUT, network: bool = False, folder: str = "",
         root: bool = False, powers: list[str] | None = None, shown: str | None = None, kind: str = "",
         cwd: str = "", system: str = "", arch: str = "", hosts=None) -> str:
    """run_code and run_shell: ask, run, report. `shown`: what the user sees as the code (the
    shell's command, not its wrapper)."""
    lang = sandbox.language_name(language)
    fixed, chosen, cpu, why = pick(system, arch)
    if why := why or missing(chosen):
        return f"NOT RUN: {why}"
    use, why = sandbox.choose(BACKEND, lang)
    if not use:
        return f"NOT RUN: {why}"
    if refused := sandbox.system_refused(use, chosen) or sandbox.arch_refused(use, cpu):
        return f"NOT RUN: {refused}"
    if use == "seatbelt" and sandbox.program_for(lang) is None:
        return f"NOT RUN: {language!r} is not available. This Mac has: {', '.join(sandbox.languages())}"
    if use == "seatbelt" and not sandbox.available():
        return "NOT RUN: no sandbox is available on this computer"
    network, hosts, why = scope_asked(network, hosts, use)
    if why:
        return f"NOT RUN: {why}"
    folder = os.path.expanduser(folder.strip()) if folder else ""
    if folder and sandbox.too_wide(folder):
        return f"NOT RUN: {folder} is too wide to hand to the sandbox: choose a folder inside it"
    if isinstance(powers, str):
        powers = [p for p in powers.replace(",", " ").split()]
    names, unknown = sandbox.power_names(powers)
    if unknown:
        return f"NOT RUN: unknown powers {', '.join(unknown)}. The ones there are: {', '.join(sandbox.POWERS)}"
    root = bool(root)
    if refused := sandbox.privileges_refused(use, root, names):
        return f"NOT RUN: {refused}"
    timeout = max(1, min(int(timeout_seconds or sandbox.DEFAULT_TIMEOUT), sandbox.MAX_TIMEOUT))
    shown = code if shown is None else shown
    name = sandbox.kind(BACKEND, lang, chosen, cpu)
    request = {"language": lang, "arch": cpu, "code": shown[:CODE_SHOWN], "code_cut": len(shown) > CODE_SHOWN,
               "purpose": purpose.strip()[:500], "files": sorted((files or {}).keys())[:50],
               "network": bool(network), "hosts": hosts, "folder": folder, "root": root, "powers": names,
               "use": use, "timeout": timeout, "sandbox": name, "system": chosen.id if chosen else "",
               "permissions": sandbox.permissions(use, name, network=bool(network), folder=folder, root=root,
                                                  powers=names, timeout=timeout, system=chosen,
                                                  image=sandbox.image_for(lang, chosen)[0], fixed=fixed,
                                                  arch=cpu, hosts=hosts)}
    if kind:
        request["kind"] = kind
    if kind == "shell":
        request["cwd"] = cwd
        request["permissions"].insert(1 + bool(chosen or fixed) + (cpu == sandbox.INTEL), {"label": "Starts in", "warn": False,
                                          "value": f"{cwd} (the shell's folder: where the last command ended)"})
    allowed, how, rid = ask(request)
    if not allowed:
        report = f"sandbox: {name}\nNOT RUN: {how}"
    else:
        res = sandbox.run(lang, code, str(WORKSPACE), files=files, stdin=stdin, timeout=request["timeout"],
                          network=bool(network), folder=folder, backend=BACKEND, root=root, powers=names,
                          box=BOX, system=chosen, arch=cpu, hosts=hosts, network_log=NETWORK_LOG)
        report = sandbox.report(res, network=bool(network), folder=folder, note=how, root=root, powers=names,
                                hosts=hosts)
    with _recent_lock:
        RECENT.append({"when": time.strftime("%H:%M:%S"), "language": ("shell" if kind == "shell" else lang) +
                       (f" ({chosen.id})" if chosen else "") + (" (Intel)" if cpu == sandbox.INTEL else ""),
                       "purpose": request["purpose"], "report": report})
    report = reset_note() + report
    if rid and APPROVALS is not None and allowed:
        # For the chat's card, in case nobody waits for this answer any more.
        with contextlib.suppress(OSError):
            _write_json(APPROVALS / f"{rid}.result.json", {"report": report})
    return report


def _watch(job: "sandbox.Job") -> None:
    """Until the job ends: stop it if it writes too much, or when the app asks (its Stop
    button leaves <id>.stop); then write how it ended."""
    stop_file = Path(JOBS_DIR) / f"{job.id}.stop"
    while job.proc.poll() is None:
        try:
            if job.out.stat().st_size > sandbox.MAX_JOB_OUTPUT:
                sandbox.stop_job(job, f"output limit ({sandbox.MAX_JOB_OUTPUT >> 20} MB)")
        except OSError:
            pass
        if stop_file.exists():
            sandbox.stop_job(job, "stopped by the user")
        time.sleep(0.5)
    sandbox.finish_job(job)
    with contextlib.suppress(OSError):
        stop_file.unlink()


@mcp.tool()
def start_job(command: str, purpose: str = "", timeout_minutes: int = 30, network: bool = False,
              root: bool = False, powers: list[str] | None = None, system: str = "", arch: str = "",
              hosts: list[str] | None = None) -> str:
    """Start a long bash command (sh in a system without bash) in the background, once the user approves it: a listener, a scan,
    a build. Returns its job id at once; read its output with job_output, end it with stop_job.
    It starts in the chat's shell's folder, with its exported variables, and sees what was
    installed in the box. timeout_minutes: it is stopped after this long (at most 240). network,
    hosts, root, powers, system, arch: as for run_code. Only in an Apple container or Docker.
    """
    return _start(command, purpose, timeout_minutes, network=network, root=root, powers=powers, system=system,
                  arch=arch, hosts=hosts)


@mcp.tool()
def start_app(command: str, purpose: str = "", timeout_minutes: int = 60, network: bool = False,
              system: str = "", arch: str = "", hosts: list[str] | None = None) -> str:
    """Start a GUI (X11) program in the background on a virtual screen (1280×800) that the user sees
    and can use on its card in the chat, once they approve it: a browser, an IDE, a game, a
    disassembler's GUI, a Windows program under Wine. Look at it with screenshot. It runs in the
    chat's box, like start_job (same options), on DISPLAY :1; the screen goes when the command
    ends (end a long-running one with stop_job). Needs TigerVNC's Xvnc in the box first: install it
    with install_tools (apt: tigervnc-standalone-server; apk and pacman: tigervnc; dnf:
    tigervnc-server-minimal), plus the program itself, and a window manager (openbox) so its windows
    get title bars and can be moved, resized and stacked: the screen starts openbox, fluxbox, icewm,
    xfwm4 or twm by itself when one is there. Colour works (24-bit). Only in an Apple container.
    Your other runs (run_shell, run_code) are boxes of their own and can't reach this screen: put
    what should run on it in this command (or start another app), and look with screenshot.
    """
    return _start(command, purpose, timeout_minutes, network=network, system=system, arch=arch, hosts=hosts,
                  display=True)


@mcp.tool()
def screenshot(job_id: str = ""):
    """A picture of a GUI program's virtual screen (start_app), as the user sees it on its card. job_id: the app's job; leave it out for the newest one still running."""
    _adopt_all()
    with _jobs_lock:
        apps = [j for j in JOBS.values() if j.display and j.proc.poll() is None]
    job = next((j for j in apps if j.id == job_id), None) if job_id else (apps[-1] if apps else None)
    if job is None:
        return (f"NO SCREEN: {job_id} isn't a GUI program that's running" if job_id
                else "NO SCREEN: no GUI program is running (start one with start_app)")
    try:
        png, w, h = vdisplay.screenshot(job.display)
    except vdisplay.VNCError as e:
        return f"NO SCREEN: {e} (if the app just started, wait a moment and try again)"
    # For the chat too: the app shows each one in the conversation (whatever the model does with it).
    saved = ""
    with contextlib.suppress(OSError):
        shots = Path(JOBS_DIR) / "shots"
        shots.mkdir(parents=True, exist_ok=True)
        name = f"{time.strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:4]}-{job.id}.png"
        tmp = shots / (name + ".part")
        tmp.write_bytes(png)
        os.replace(tmp, shots / name)
        saved = " (the user sees it in the chat)"
    return [f"{job.id}'s screen, {w}×{h}{saved}:", Image(data=png, format="png")]


def _start(command: str, purpose: str = "", timeout_minutes: int = 30, *, network: bool = False,
           root: bool = False, powers: list[str] | None = None, system: str = "", arch: str = "",
           hosts=None, display: bool = False) -> str:
    """start_job and start_app: ask, start, report."""
    fixed, chosen, cpu, why = pick(system, arch)
    if why := why or missing(chosen):
        return f"NOT STARTED: {why}"
    shell = sandbox.shell_language(chosen)
    use, why = sandbox.choose(BACKEND, shell)
    if not use or not sandbox.BACKENDS[use].jobs:
        return (f"NOT STARTED: long jobs need {sandbox.job_names()}; this chat's runs use "
                f"{sandbox.BACKENDS[use].title}" if use else f"NOT STARTED: {why}")
    if display and not sandbox.BACKENDS[use].displays:
        return (f"NOT STARTED: GUI programs need an Apple container; this chat's runs use "
                f"{sandbox.BACKENDS[use].title}")
    if isinstance(powers, str):
        powers = powers.replace(",", " ").split()
    names, unknown = sandbox.power_names(powers)
    if unknown:
        return f"NOT STARTED: unknown powers {', '.join(unknown)}. The ones there are: {', '.join(sandbox.POWERS)}"
    if refused := sandbox.arch_refused(use, cpu):
        return f"NOT STARTED: {refused}"
    network, hosts, why = scope_asked(network, hosts, use)
    if why:
        return f"NOT STARTED: {why}"
    timeout = max(60, min(int(timeout_minutes or 30) * 60, sandbox.MAX_JOB_TIMEOUT))
    cwd = sandbox.shell_cwd(str(WORKSPACE))
    name = sandbox.kind(BACKEND, shell, chosen, cpu)
    perms = sandbox.job_permissions(use, name, network=bool(network), root=bool(root), powers=names, timeout=timeout,
                                    system=chosen, fixed=fixed, arch=cpu, hosts=hosts)
    perms.insert(1 + bool(chosen or fixed) + (cpu == sandbox.INTEL), {"label": "Starts in", "value": f"{cwd} (the shell's folder)",
                                               "warn": False})
    if display:
        perms.insert(1, {"label": "Display", "warn": False,
                         "value": "a virtual screen in the box (1280×800), shown on this card, where you can use "
                                  "it too (⤢ Larger view shows it over the window); the model can take screenshots of it"})
    request = {"kind": "app" if display else "job", "language": shell, "sandbox": name, "system": chosen.id if chosen else "", "arch": cpu, "code": command[:CODE_SHOWN], "code_cut": len(command) > CODE_SHOWN,
               "purpose": purpose.strip()[:500], "files": [], "network": bool(network), "hosts": hosts, "folder": "",
               "root": bool(root), "powers": names, "use": use, "timeout": timeout, "cwd": cwd,
               "permissions": perms}
    allowed, how, rid = ask(request)
    if not allowed:
        report = f"sandbox: {name}\nNOT STARTED: {how}"
    else:
        job_id = "job-" + uuid.uuid4().hex[:6]
        job, why = sandbox.start_job(job_id, command, str(WORKSPACE), JOBS_DIR, box=BOX, backend=BACKEND,
                                     network=bool(network), root=bool(root), powers=names, timeout=timeout,
                                     system=chosen, arch=cpu, hosts=hosts, network_log=NETWORK_LOG, display=display,
                                     owner_pid=OWNER_PID)
        if not job:
            report = f"sandbox: {name}\nNOT STARTED: {why}"
        else:
            with _jobs_lock:
                JOBS[job_id] = job
            threading.Thread(target=_watch, args=(job,), daemon=True).start()
            report = (f"sandbox: {name} ({sandbox.describe(bool(network), '', bool(root), names, use == 'docker', hosts)}) "
                      f"· {how}\n{'APP' if display else 'JOB'} STARTED: {job_id}, running in the background for up to "
                      f"{timeout // 60} min. Read its output with job_output(\"{job_id}\"); stop it with stop_job."
                      + (" Its screen shows on its card in the chat; look at it with screenshot." if display else ""))
            if rid and APPROVALS is not None:
                with contextlib.suppress(OSError):
                    _write_json(APPROVALS / f"{rid}.job", {"job": job_id})
    report = reset_note() + report
    if rid and APPROVALS is not None and allowed:
        with contextlib.suppress(OSError):
            _write_json(APPROVALS / f"{rid}.result.json", {"report": report})
    return report


def _find_job(job_id: str):
    job_id = (job_id or "").strip()
    with _jobs_lock:
        job = JOBS.get(job_id)
    return job or _adopt(job_id)


def _adopt(job_id: str):
    """A job an earlier code runner of this chat started, still running (Codex ends its servers
    between messages): this one looks after it from now on."""
    if not job_id or not JOBS_DIR or not re.fullmatch(r"job-[0-9a-z]{1,20}", job_id):
        return None
    job = sandbox.adopt_job(JOBS_DIR, job_id)
    if job is None:
        return None
    with _jobs_lock:
        if job_id in JOBS:
            return JOBS[job_id]
        JOBS[job_id] = job
    threading.Thread(target=_watch, args=(job,), daemon=True).start()
    return job


def _adopt_all() -> None:
    for f in sorted(Path(JOBS_DIR).glob("job-*.json")) if JOBS_DIR else []:
        if not f.name.endswith(".vm.json"):
            _adopt(f.stem)


@mcp.tool()
def job_output(job_id: str, lines: int = 100) -> str:
    """A job's state and the last `lines` lines it wrote. No approval needed."""
    job = _find_job(job_id)
    if not job:
        return f"ERROR: no job {job_id!r}. Jobs: {', '.join(JOBS) or 'none'}"
    try:
        info = json.loads(job.status.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        info = {"state": "running"}
    state = info.get("state", "running")
    head = f"{job.id}: {state}"
    if state != "running":
        head += f" · exit code {info.get('exit_code')}" + (f" · {info['why']}" if info.get("why") else "")
    head += f" · {round(time.time() - job.started) if state == 'running' else info.get('seconds')} s"
    return head + "\n--- output (last lines) ---\n" + (sandbox.job_output(job, lines) or "(no output yet)")


@mcp.tool()
def stop_job(job_id: str) -> str:
    """Stop a running job. No approval needed."""
    job = _find_job(job_id)
    if not job:
        return f"ERROR: no job {job_id!r}"
    if job.proc.poll() is None:
        sandbox.stop_job(job, "stopped by the model")
    for _ in range(40):                       # its watcher writes how it ended
        if job.status.exists() and '"running"' not in job.status.read_text(encoding="utf-8"):
            break
        time.sleep(0.25)
    return job_output(job_id, 20)


@mcp.tool()
def list_jobs() -> str:
    """This chat's jobs (since its code runner started) and their states."""
    _adopt_all()
    with _jobs_lock:
        jobs = list(JOBS.values())
    if not jobs:
        return "No jobs."
    lines = []
    for j in jobs:
        try:
            st = json.loads(j.status.read_text(encoding="utf-8")).get("state", "?")
        except (OSError, ValueError):
            st = "?"
        lines.append(f"{j.id}: {st} · {j.command[:120]}")
    return "\n".join(lines)


def reset_note() -> str:
    """A note for the model when the user reset the box since this server started (the app
    writes box_reset.json next to the box): once. A reset before it started reached the model
    with the user's next message."""
    global _reset_seen
    marker = Path(BOX).parent / "box_reset.json" if BOX else None
    try:
        when = marker.stat().st_mtime if marker else 0.0
    except OSError:
        return ""
    if when <= max(STARTED, _reset_seen):
        return ""
    _reset_seen = when
    try:
        had = json.loads(marker.read_text(encoding="utf-8")).get("had") or []
    except (OSError, ValueError, AttributeError):
        had = []
    gone = f" ({', '.join(had)})" if had else ""
    return (f"NOTE: the user reset this chat's box at {time.strftime('%H:%M', time.localtime(when))}: what was "
            f"installed in it{gone} is gone, and runs start from the plain image again. Ask with install_tools "
            "if you need a tool again.\n")


def _note_installed(manager: str, packages: list[str], system: str = "", arch: str = "arm64") -> None:
    """What the box has, for the chat to show (<box>/installed.json)."""
    f = Path(BOX) / "installed.json"
    try:
        done = json.loads(f.read_text(encoding="utf-8")) if f.exists() else []
    except (OSError, ValueError):
        done = []
    done.append({"manager": manager, "packages": packages, "when": time.strftime("%Y-%m-%d %H:%M"),
                 **({"system": system} if system else {}), **({"arch": arch} if arch == sandbox.INTEL else {})})
    with contextlib.suppress(OSError):
        Path(BOX).mkdir(parents=True, exist_ok=True)
        _write_json(f, done)


@mcp.tool()
def install_tools(manager: str, packages: list[str], purpose: str = "", system: str = "", arch: str = "") -> str:
    """Ask the user to install tools in this chat's box, so later runs can use them. Returns how it went.

    manager: in the standard images: apt (Debian packages: nmap, binwalk, gdb, radare2 ...; for
        python, bash and sh runs), pip (Python packages; for python runs) or npm (global Node
        packages; for javascript runs). In a system: its own manager (list_systems: apt, apk,
        dnf, zypper or pacman), or pip and npm once python3 or node is installed in it.
    system: install into that system's box (list_systems); leave it out for the standard images.
    arch: x86_64 to install into the Intel variant's box (as run_code's arch).
    packages: plain package names, optionally with a version (apt: name=version, pip: name==1.2,
        npm: name@1.2). No web addresses, paths or options.
    purpose: one line for the user: what the tools are for.
    The install runs as root with the network, for the install only; the user sees where the
    packages come from before saying yes. They stay in the box until the user resets it.
    """
    manager = (manager or "").strip().lower()
    if isinstance(packages, str):
        packages = packages.replace(",", " ").split()
    packages = [str(p).strip() for p in packages or [] if str(p).strip()]
    fixed, chosen, cpu, why = pick(system, arch)
    if why:
        return f"NOT INSTALLED: {why}"
    if refused := sandbox.install_refused(manager, packages, chosen) or \
            sandbox.extras_refused(sandbox.package_extras(manager, packages)):
        return f"NOT INSTALLED: {refused}"
    lang = sandbox.install_language(manager, chosen)
    use, why = sandbox.choose(BACKEND, lang)
    if not use or not sandbox.BACKENDS[use].linux:
        return (f"NOT INSTALLED: installing tools needs {sandbox.linux_names()}; this chat's runs use "
                f"{sandbox.BACKENDS[use].title}" if use else f"NOT INSTALLED: {why}")
    if refused := sandbox.arch_refused(use, cpu):
        return f"NOT INSTALLED: {refused}"
    name = sandbox.kind(BACKEND, lang, chosen, cpu)
    command = sandbox.install_command(manager, packages, chosen)
    request = {"kind": "install", "language": lang, "manager": manager, "packages": packages,
               "sandbox": name, "system": chosen.id if chosen else "", "arch": cpu,
               "code": command, "code_cut": False, "purpose": purpose.strip()[:500], "files": [],
               "network": True, "folder": "", "root": True, "powers": [], "use": use,
               "timeout": sandbox.INSTALL_TIMEOUT,
               "permissions": sandbox.install_permissions(use, name, manager, packages, system=chosen,
                                                          fixed=fixed, arch=cpu)}
    allowed, how, rid = ask(request)
    what = f"{manager}: {', '.join(packages)}"
    if not allowed:
        report = f"sandbox: {name}\nNOT INSTALLED ({what}): {how}"
    else:
        res = sandbox.install(manager, packages, str(WORKSPACE), BOX, backend=BACKEND, system=chosen, arch=cpu)
        report = sandbox.report(res, network=True, root=True, note=how)
        if not res.error:
            ok = res.exit_code == 0 and not res.stopped
            if ok:
                _note_installed(manager, packages, chosen.id if chosen else "", cpu)
            box = (f"the {chosen.name} box" if chosen else "this chat's box") + \
                (" (its Intel variant's)" if cpu == sandbox.INTEL and not (chosen and chosen.arch == sandbox.INTEL) else "")
            report += ("\n" + (f"INSTALLED ({what}) in {box}: later runs can use it."
                               if ok else f"THE INSTALL FAILED ({what}): see its output above."))
    report = reset_note() + report
    with _recent_lock:
        RECENT.append({"when": time.strftime("%H:%M:%S"), "language": f"install ({manager})",
                       "purpose": request["purpose"], "report": report})
    if rid and APPROVALS is not None and allowed:
        with contextlib.suppress(OSError):
            _write_json(APPROVALS / f"{rid}.result.json", {"report": report})
    return report


@mcp.tool()
def list_systems() -> str:
    """The Linux systems runs can use (the `system` of run_code, run_shell, start_job and
    install_tools), and whether the user set one for this chat. No approval needed."""
    fixed, chosen = chat_system()
    lines = []
    if fixed:
        lines.append(f"The user set this chat's system to {chosen.name if chosen else 'standard'}: every run uses "
                     "it; leave `system` out.")
    lines.append(f"{sandbox.STANDARD}: the language's own image (Debian, with python, node, ruby or perl ready; "
                 "installs with apt, pip or npm). The default.")
    names = {k: v["name"] for k, v in sandbox.switches().items()}
    off = lambda need: [names[e] for e in need if e not in sandbox.EXTRAS_ON]
    for s in sandbox.systems().values():
        lines.append(f"{s.id}: {s.name} ({s.image}) · installs with {s.manager} · shell {s.shell}"
                     + (" · Intel (x86_64) only, through Rosetta" if s.arch == sandbox.INTEL else "")
                     + (f" · {s.about}" if s.about else "") + (" · added by the user" if s.own else "")
                     + (f" · from the {s.plugin} plugin" if s.plugin else "")
                     + (f" · OFF: needs {' and '.join(off(sandbox.system_extras(s)))}, which the user has not "
                        f"turned on" if off(sandbox.system_extras(s)) else ""))
    if "intel" in sandbox.EXTRAS_ON:
        rosetta = sandbox.rosetta_state()
        lines.append("Any of them can also run as Intel (x86_64), through Rosetta, with arch=\"x86_64\": "
                     + {"installed": "Rosetta is installed.",
                        "not installed": "but Rosetta is not installed on this Mac (the user can install it)."}
                     .get(rosetta, "not on this Mac."))
    else:
        lines.append("Intel (x86_64) programs: turned off by the user.")
    lines.append("Other CPUs (ARM 32-bit, MIPS, RISC-V, PowerPC): install qemu-user and use qemu-<cpu>."
                 if "cpus" in sandbox.EXTRAS_ON else "Other CPUs' programs (emulators such as qemu-user): turned off "
                 "by the user.")
    if any(off(sandbox.system_extras(s)) for s in sandbox.systems().values()) or sandbox.EXTRAS_ON != set(names):
        lines.append(f"What is turned off works once the user turns it on in {sandbox.EXTRAS_WHERE} and starts "
                     "the chat again.")
    return "\n".join(lines)


@mcp.tool()
def recent_runs(count: int = 5) -> str:
    """The last runs of run_code (newest last), with their output: for a run whose result you did
    not wait for, or no longer have."""
    with _recent_lock:
        runs = list(RECENT)[-max(1, min(int(count or 5), 20)):]
    if not runs:
        return "No runs yet."
    return "\n\n".join(f"[{r['when']}] {r['language']}: {r['purpose'] or '(no purpose given)'}\n{r['report']}"
                       for r in runs)


@mcp.tool()
def list_files(path: str = ".") -> str:
    """List the workspace (or a folder in it): what earlier runs left there. No approval needed."""
    try:
        d = _inside(path)
    except ValueError as e:
        return f"ERROR: {e}"
    if not d.is_dir():
        return f"ERROR: not a folder in the workspace: {path}"
    entries = sorted((e for e in d.iterdir() if e.name != ".tmp"), key=lambda e: (not e.is_dir(), e.name.lower()))
    lines = [f"{e.name}/" if e.is_dir() else f"{e.name}  ({e.stat().st_size} bytes)" for e in entries[:500]]
    return "\n".join(lines) or "(empty)"


@mcp.tool()
def read_file(path: str, offset: int = 0, limit: int = 400) -> str:
    """Read a text file from the workspace. `offset`/`limit` are line numbers. No approval needed."""
    try:
        f = _inside(path)
    except ValueError as e:
        return f"ERROR: {e}"
    if not f.is_file():
        return f"ERROR: not a file in the workspace: {path}"
    lines = f.read_text(encoding="utf-8", errors="replace").splitlines()
    chunk = "\n".join(lines[offset:offset + limit])
    if len(chunk) > 40_000:
        chunk = chunk[:40_000] + "\n...(cut short)"
    return f"{path} (lines {offset}-{min(offset + limit, len(lines))} of {len(lines)})\n{chunk}"


def main(argv=None):
    global WORKSPACE, APPROVALS, ALLOW_FILE, SYSTEM_FILE, WHO, BACKEND, BOX, JOBS_DIR, NETWORK_LOG, OWNER_PID
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--workspace", required=True, help="the chat's workspace folder")
    ap.add_argument("--approvals", help="folder where requests wait for the app's answer")
    ap.add_argument("--allow-file", help="JSON the app writes: the chat's approval mode (see the top)")
    ap.add_argument("--system-file", help="JSON the app writes: the chat's system, if the user set one")
    ap.add_argument("--systems", default="", help="the user's own systems (sandbox_systems.json, data folder)")
    ap.add_argument("--who", default="", help="who is asking, shown with each request")
    ap.add_argument("--box", default="", help="the chat's box (default: \"box\" next to the workspace)")
    ap.add_argument("--http", type=int, default=0, metavar="PORT",
                    help="serve MCP over HTTP on 127.0.0.1:PORT instead of stdio")
    ap.add_argument("--path", default="/mcp", help="with --http: the URL path to serve it at")
    ap.add_argument("--sandbox", default="auto",
                    help="auto: an Apple container if this Mac can, else Docker if it is running, else Seatbelt")
    ap.add_argument("--extras", default="", help="emulation the user turned on: intel, cpus, windows "
                    "(comma-separated; Settings › Sandbox)")
    ap.add_argument("--plugin", action="append", default=[], metavar="DIR",
                    help="a plugin that is on whose systems and switches runs can use (the app checked it)")
    ap.add_argument("--backend-plugin", action="append", default=[], metavar="ID=DIR",
                    help="a plugin's sandbox that passed the probes (the app checked it): its id and folder")
    ap.add_argument("--backend-digest", action="append", default=[], metavar="ID=DIGEST",
                    help="its files' digest when it passed the probes: checked before its program starts")
    ap.add_argument("--plugin-data", default="", help="the plugins' storage (<data>/plugin-data)")
    ap.add_argument("--sdk", default="", help="aiconsole_plugin, to drive plugins' sandboxes")
    ap.add_argument("--vm-helper", default="", help="the aiconsole-vm helper (Apple containers)")
    ap.add_argument("--owner-pid", type=int, default=0, help="QwO's pid: background jobs end with it")
    ap.add_argument("--vm-dir", default="", help="where its kernel and images are kept")
    a = ap.parse_args(argv)
    WORKSPACE = Path(a.workspace).expanduser()
    WORKSPACE.mkdir(parents=True, exist_ok=True)
    APPROVALS = Path(a.approvals).expanduser() if a.approvals else None
    ALLOW_FILE = Path(a.allow_file).expanduser() if a.allow_file else None
    SYSTEM_FILE = Path(a.system_file).expanduser() if a.system_file else None
    if a.systems:
        sandbox.USER_SYSTEMS = str(Path(a.systems).expanduser())
    WHO = a.who or os.environ.get("AI_CONSOLE_WORKER", "")
    BOX = str(Path(a.box).expanduser() if a.box else WORKSPACE.parent / "box")
    NETWORK_LOG = str(WORKSPACE.parent / "network.jsonl")
    OWNER_PID = a.owner_pid
    JOBS_DIR = str(WORKSPACE.parent / "sandbox_jobs")
    BACKEND = a.sandbox
    sandbox.PLUGIN_DIRS = [str(Path(d).expanduser()) for d in a.plugin]
    if a.sdk:
        sandbox.SDK_DIR = a.sdk
    for entry in a.backend_plugin:
        if why := sandbox.register_plugin_backend(entry, a.plugin_data):
            print(f"mcp_sandbox: {why}", file=sys.stderr)
    for entry in a.backend_digest:
        bid, _, digest = entry.partition("=")
        if isinstance(sandbox.BACKENDS.get(bid), sandbox.PluginBackend):
            sandbox.BACKENDS[bid].digest = digest
    sandbox.EXTRAS_ON = sandbox.parse_extras(a.extras)
    if a.vm_helper:
        sandbox.VM_HELPER = a.vm_helper
    if a.vm_dir:
        sandbox.VM_DIR = a.vm_dir
    if a.http:
        mcp.settings.host = "127.0.0.1"
        mcp.settings.port = a.http
        mcp.settings.streamable_http_path = a.path
        mcp.run(transport="streamable-http")
    else:
        # Stopped by its client (Codex ends its servers with each message): take back
        # what still waits, so that the chat doesn't keep asking about it.
        signal.signal(signal.SIGTERM, lambda *_: (_cleanup(), os._exit(0)))
        _adopt_all()                          # what an earlier server of this chat left running
        mcp.run()


if __name__ == "__main__":
    main()
