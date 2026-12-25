#!/usr/bin/env python3
"""Run a model's code in a sandbox, with limits. Used by mcp_sandbox.py.

Three sandboxes, chosen per run (`backend`): "auto" uses an Apple container
when this Mac can (macOS 26 or later, Apple silicon, and its kernel has been
downloaded), else Docker when Docker is already running (it is never started
from here), else Seatbelt; "apple", "docker" or "seatbelt" use only that one.

Apple container: a lightweight Linux virtual machine of its own for each run
(Apple's Containerization, through the aiconsole-vm helper: vm/), booting the
kernel in vm_kernel.json, with the same image per language as Docker. In it
the program runs as your user id with no capabilities, no new privileges, a
read-only system, a 256 MB /tmp, 64 processes, files of at most 200 MB, the
VM's memory and CPUs as its limits, and only the workspace (at /workspace)
and an allowed folder shared in. No network unless the run is allowed it. Nothing of this
Mac is in the VM: not even its kernel.

A run in an Apple container or Docker may name a system instead (systems(): Kali,
Ubuntu, Debian, Alpine, Fedora, openSUSE, and the user's own): that Linux's image,
with the same walls, and a box of its own. In an Apple container a run may also be for
Intel (x86_64): the image's Intel variant, through Rosetta (pick_arch()).

Docker: a container of a small official image for the language (pulled the
first time), with no network, a read-only system, your user id (not root), no
Linux capabilities, a 256 MB /tmp, memory, CPU and process limits, and only
the chat's workspace (at /workspace) and a folder the user allowed for the run
mounted. It
runs in Docker's Linux VM, so it does not share this Mac's kernel.

Seatbelt is macOS's own (`sandbox-exec`, the mechanism the App Store sandbox
is built on): nothing to install. The profile denies everything by default
and then allows only what running a program needs:

  - reading the system (/usr, /System, ...) and the interpreter's own folder;
  - reading and writing the chat's workspace folder (its HOME and TMPDIR);
  - nothing else in your home folder: not ~/.ssh, ~/.codex, the keychains,
    your documents. Their names can't even be listed;
  - no network, unless the user allowed it for this one run;
  - one folder of yours, read-write, only if the user allowed it for this run.

On top of that: a clean environment (none of the app's API keys), a time
limit, CPU, file-size and process limits, and memory watched (the run is
stopped if it uses too much). Every process the code starts runs in the same
sandbox, and all of them are stopped when the run ends.
"""
from __future__ import annotations

import os
import resource
import shutil
import signal
import subprocess
import sys
import contextlib
import fcntl
import hashlib
import fnmatch
import json
import re
import shlex
import threading
import time
import tempfile
import uuid
from dataclasses import dataclass, field
from pathlib import Path

import display as vdisplay
import netscope

SANDBOX_EXEC = "/usr/bin/sandbox-exec"
MAX_OUTPUT = 40_000              # characters of stdout / stderr kept, each
MAX_TIMEOUT = 600
DEFAULT_TIMEOUT = 60
MAX_MEMORY_MB = 2048             # all of the run's processes together
MAX_FILE_MB = 200                # largest file the code may write
MAX_PROCESSES = 64               # processes the run may have besides yours

# What a program needs to read to start at all. Anything not here (or the
# interpreter's folder, or the workspace) is denied.
SYSTEM_READ = [
    "/usr", "/bin", "/sbin", "/System", "/Library/Apple", "/Library/Frameworks",
    "/Library/Ruby", "/Library/Perl", "/Library/Python", "/Library/Developer/CommandLineTools", "/Applications/Xcode.app/Contents/Developer",
    "/private/etc", "/private/var/db/dyld", "/private/var/db/timezone", "/private/var/select",
    "/dev", "/opt/homebrew", "/usr/local",
]
SYSTEM_LITERALS = ["/", "/etc", "/var", "/tmp", "/private", "/private/var", "/private/var/db"]

LANGUAGES = {
    # language: (file name, how to find the program)
    "python":     ("main.py", "python"),
    "bash":       ("main.sh", "/bin/bash"),
    "sh":         ("main.sh", "/bin/sh"),
    "zsh":        ("main.zsh", "/bin/zsh"),
    "javascript": ("main.js", "node"),
    "ruby":       ("main.rb", "ruby"),
    "perl":       ("main.pl", "perl"),
}
ALIASES = {"py": "python", "python3": "python", "shell": "bash", "js": "javascript", "node": "javascript"}

SEARCH_PATH = ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin"]

# What a run may ask for beyond running as you with no powers, each shown to the
# user first. Only in an Apple container or Docker: Seatbelt runs on the Mac itself.
POWERS = {                              # name: (Linux capability, what it lets the code do)
    "net_raw":          ("NET_RAW", "raw network access (ping, nmap SYN scans, crafted packets)"),
    "net_admin":        ("NET_ADMIN", "change the box's own network (interfaces, routes, its firewall)"),
    "ptrace":           ("SYS_PTRACE", "trace and debug other programs (gdb attaching, strace)"),
    "net_bind_service": ("NET_BIND_SERVICE", "listen on ports below 1024"),
}
POWER_ALIASES = {"sys_ptrace": "ptrace", "raw": "net_raw", "bind": "net_bind_service"}
# Root's powers in a container (the standard set Docker and OCI give root), plus any asked for.
ROOT_CAPS = ["CHOWN", "DAC_OVERRIDE", "FSETID", "FOWNER", "MKNOD", "NET_RAW", "SETGID", "SETUID",
             "SETFCAP", "SETPCAP", "NET_BIND_SERVICE", "SYS_CHROOT", "KILL", "AUDIT_WRITE"]


def power_names(powers) -> tuple[list[str], list[str]]:
    """The powers asked for, by their names here (sorted, once each), and any not known."""
    known, unknown = set(), []
    for p in powers or ():
        name = str(p).strip().lower().removeprefix("cap_")
        name = POWER_ALIASES.get(name, name)
        if name in POWERS:
            known.add(name)
        elif name:
            unknown.append(str(p))
    return sorted(known), unknown


def privileges_refused(use: str, root: bool, powers) -> str:
    """Why a run with these privileges can't run in sandbox `use` ("" if it can)."""
    if (root or powers) and not backend(use).linux:
        return f"root and special powers need {linux_names()}: this run would use {backend(use).away()}"
    return ""


def run_as(use: str, root: bool, powers) -> tuple[bool, list[str]]:
    """(as root?, the Linux capabilities) a run gets. Docker can give powers only to root (a
    user other than root loses them when the program starts), so there powers mean root."""
    caps = [POWERS[p][0] for p in powers or ()]
    if root:
        return True, ROOT_CAPS + [c for c in caps if c not in ROOT_CAPS]
    if caps and backend(use).powers_need_root:
        return True, caps
    return False, caps


def system_refused(use: str, system: "System | None") -> str:
    """Why a run in `system` can't run in sandbox `use` ("" if it can)."""
    if system is not None and not backend(use).linux:
        return f"{system.name} needs {linux_names()}: this run would use {backend(use).away()}"
    return ""


def permissions(use: str, sandbox_name: str, *, network: bool, folder: str, root: bool, powers,
                timeout: float, memory_mb: int = MAX_MEMORY_MB, system: "System | None" = None,
                image: str = "", fixed: bool = False, arch: str = "arm64", hosts=()) -> list[dict]:
    """What a run asks for, one line each, for the user to see before allowing it:
    [{"label", "value", "warn"}]. Every line is there, risky or not. A System line when the
    run names one (or the chat has one set: `fixed`)."""
    as_root, caps = run_as(use, root, powers)
    lines = [{"label": "Sandbox", "value": sandbox_name, "warn": False}]
    if isinstance(backend(use), PluginBackend):
        b = backend(use)
        lines.append({"label": "Isolation", "warn": True,
                      "value": f"{ISOLATION_WORDS[b.isolation]}, as the {b.plugin} plugin describes it (it passed the "
                               "app's checks: no network, none of your files)"})
    if system is not None or fixed:
        lines.append(system_line(system, image, fixed))
    if arch == INTEL:
        lines.append(arch_line(arch))
    lines.append(network_line(network, hosts))
    # One line per thing to look at, so that each ⚠ marks the thing itself, not a list.
    if root:
        lines.append({"label": "Runs as", "value": "root", "warn": True})
    elif as_root:
        lines.append({"label": "Runs as", "value": "root (Docker gives powers only to root)", "warn": True})
    else:
        lines.append({"label": "Runs as", "value": "you (not root)", "warn": False})
    if root:
        lines.append({"label": "Powers", "value": "root's usual powers in a container", "warn": False})
    extra = [q for q in powers if not (root and POWERS[q][0] in ROOT_CAPS)]
    for q in extra:
        lines.append({"label": "Powers", "value": POWERS[q][1], "warn": True})
    if not root and not extra:
        lines.append({"label": "Powers", "value": "none", "warn": False})
    if as_root and backend(use).root_warning:
        lines.append({"label": "Note", "warn": True, "value": backend(use).root_warning})
    lines.append({"label": "Your files", "warn": bool(folder),
                  "value": f"may read and change {folder}" if folder else "none: only this chat's workspace"})
    lines.append({"label": "Limits", "warn": False,
                  "value": f"stops after {int(timeout)} s, {memory_mb} MB of memory"})
    return lines


# ---- a chat's box: what its installs put in the system, kept between runs ----------

# How each kind of install is done, in the box of which language's image, from where.
INSTALLERS = {
    "apt": {"language": "bash", "source": "Debian's package servers (deb.debian.org)",
            "name": re.compile(r"^[a-z0-9][a-z0-9+.-]{0,99}(=[A-Za-z0-9.+~:-]{1,60})?$"),
            "command": lambda pk: "apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq "
                                  "--no-install-recommends " + " ".join(map(shlex.quote, pk)) +
                                  " && rm -rf /var/lib/apt/lists/*"},
    "pip": {"language": "python", "source": "the Python Package Index (pypi.org)",
            "name": re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,99}(\[[A-Za-z0-9,._-]{1,60}\])?"
                               r"((==|>=|<=|~=|!=|<|>)[A-Za-z0-9.*+!-]{1,40})?$"),
            "command": lambda pk: "pip install --no-cache-dir --root-user-action=ignore --disable-pip-version-check "
                                  "-q " + " ".join(map(shlex.quote, pk))},
    "npm": {"language": "javascript", "source": "the npm registry (registry.npmjs.org)",
            "name": re.compile(r"^(@[a-z0-9][a-z0-9._~-]{0,60}/)?[a-z0-9][a-z0-9._~-]{0,99}(@[A-Za-z0-9.^~<>=*-]{1,40})?$"),
            "command": lambda pk: "npm install -g --no-fund --no-audit --loglevel=error " + " ".join(map(shlex.quote, pk))},
}
_PLAIN = re.compile(r"^[A-Za-z0-9][A-Za-z0-9+._-]{0,99}$")
# The systems' own package managers (a system's "manager"): its source is the system's.
INSTALLERS.update({
    "apk": {"name": re.compile(r"^[a-z0-9][a-z0-9+._-]{0,99}(=[A-Za-z0-9.+_~-]{1,60})?$"),
            "command": lambda pk: "apk add --no-cache -q " + " ".join(map(shlex.quote, pk))},
    "dnf": {"name": _PLAIN,
            "command": lambda pk: "dnf install -y -q --setopt=install_weak_deps=False " +
                                  " ".join(map(shlex.quote, pk)) + " && dnf clean all -q"},
    "zypper": {"name": _PLAIN,
               "command": lambda pk: "zypper --non-interactive --quiet install --no-recommends " +
                                     " ".join(map(shlex.quote, pk)) + " && zypper --quiet clean --all"},
    "pacman": {"name": _PLAIN,
               # (pacman's own sandbox uses seccomp, which Rosetta lacks: the VM is the sandbox here)
               # (and no kernel: a container never boots one; Wine's ntsync-autoload would pull it in)
               "command": lambda pk: "pacman -Sy --noconfirm --needed --noprogressbar --disable-sandbox "
                                     "--assume-installed NTSYNC-MODULE=1 " +
                                     " ".join(map(shlex.quote, pk)) +
                                     " && find /var/cache/pacman/pkg -type f -delete"},
})
INSTALL_TIMEOUT = 900
MAX_PACKAGES = 20


def install_managers(system: "System | None" = None) -> list[str]:
    """The package managers an install can use: apt, pip and npm in the standard images; in a
    system, its own manager, pip and npm (which need python3 and node in it)."""
    return ["apt", "pip", "npm"] if system is None else [system.manager, "pip", "npm"]


def install_refused(manager: str, packages, system: "System | None" = None) -> str:
    """Why this install can't be asked for ("" if it can): a manager this system doesn't have,
    a name that is not a plain package name (no URLs, paths or options), too many."""
    how = INSTALLERS.get(manager)
    there = install_managers(system)
    if not how or manager not in there:
        owners = [s.name for s in systems().values() if s.manager == manager]
        where = f"{system.name}" if system else "the standard images"
        hint = f" ({manager} is for {', '.join(owners[:3])}: name that system)" if owners and not system else ""
        return f"{where} can't install with {manager!r}: use {', '.join(there)}{hint}"
    if not packages:
        return "no packages named"
    if len(packages) > MAX_PACKAGES:
        return f"at most {MAX_PACKAGES} packages at a time"
    bad = [p for p in packages if not how["name"].match(str(p))]
    if bad:
        return (f"not a plain {manager} package name: {', '.join(map(repr, bad[:5]))} "
                "(only names, optionally with a version: no web addresses, paths or options)")
    return ""


def install_command(manager: str, packages, system: "System | None" = None) -> str:
    command = INSTALLERS[manager]["command"](list(packages))
    if system is not None and system.after_install:
        command += " && " + system.after_install.replace("{uid}", str(os.getuid())).replace("{gid}", str(os.getgid()))
    if system is not None and manager == "pip":
        # A system's own Python is "externally managed" (PEP 668): the box is only this chat's.
        command = command.replace("pip install ", "python3 -m pip install --break-system-packages ", 1)
    return command


def install_source(manager: str, system: "System | None" = None) -> str:
    if system is not None and manager == system.manager:
        return system.source
    return INSTALLERS[manager].get("source", "its package servers")


def _slug(image: str) -> str:
    return image.replace("/", "-").replace(":", "-")


def box_layer(box: str, image: str, arch: str = "arm64") -> Path:
    """An Apple container box: the layer over `image` (its Intel variant: a layer of its own)
    that keeps what was installed."""
    return Path(box) / f"{_slug(image)}{'-amd64' if arch == 'x86_64' else ''}.ext4"


def docker_box_tag(box: str, image: str) -> str:
    """A Docker box: the image Docker keeps for this chat, `image` with what was installed."""
    return f"aiconsole-box-{hashlib.sha1(str(Path(box).resolve()).encode()).hexdigest()[:12]}:{_slug(image)}"


def box_size(box: str) -> int:
    """What the box takes on disk, in bytes (its layers are sparse: only what is written counts)."""
    total = 0
    for f in Path(box).glob("*") if box else []:
        with contextlib.suppress(OSError):
            total += f.stat().st_blocks * 512
    return total


@contextlib.contextmanager
def _box_lock(box: str, image: str, arch: str = "arm64"):
    """One run at a time in a box's layer (two VMs writing one disk would break it)."""
    if not box:
        yield
        return
    Path(box).mkdir(parents=True, exist_ok=True)
    with open(box_layer(box, image, arch).with_suffix(".lock"), "a") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(f, fcntl.LOCK_UN)


def install_permissions(use: str, sandbox_name: str, manager: str, packages, *,
                        timeout: float = INSTALL_TIMEOUT, system: "System | None" = None,
                        fixed: bool = False, arch: str = "arm64") -> list[dict]:
    """What an install asks for, one line each (as permissions())."""
    lines = [{"label": "Sandbox", "value": sandbox_name, "warn": False}]
    if system is not None or fixed:
        lines.append(system_line(system, image_for(install_language(manager, system), system)[0], fixed))
    if arch == INTEL:
        lines.append(arch_line(arch))
    for p in packages:
        lines.append({"label": "Installs", "value": f"{p} ({manager})", "warn": False})
    lines.append({"label": "From", "value": install_source(manager, system), "warn": False})
    lines.append({"label": "Network", "warn": True,
                  "value": "the internet and your local network, for the install only"})
    lines.append({"label": "Runs as", "value": "root, for the install only", "warn": True})
    if backend(use).root_warning:
        lines.append({"label": "Note", "warn": True, "value": backend(use).root_warning})
    lines.append({"label": "Keeps it", "warn": False,
                  "value": "in this chat's box, until you reset it (Chat tab). Later runs can use it, each "
                           "still with only what you allow it"})
    lines.append({"label": "Your files", "value": "none: only this chat's workspace", "warn": False})
    lines.append({"label": "Limits", "value": f"stops after {int(timeout)} s", "warn": False})
    return lines


def install_language(manager: str, system: "System | None" = None) -> str:
    """Whose image an install goes into: in a system, the system's (every language shares it)."""
    return "bash" if system is not None else INSTALLERS.get(manager, {}).get("language", "bash")


def install(manager: str, packages, workspace: str, box: str, *, backend: str = "auto",
            timeout: float = INSTALL_TIMEOUT, memory_mb: int = MAX_MEMORY_MB,
            system: "System | None" = None, arch: str = "arm64") -> RunResult:
    """Install `packages` with `manager` into the chat's `box`: as root, with the network, for the
    install only. Later runs in the box (run(..., box=)) find them. In `system`, into its box."""
    lang = install_language(manager, system)
    arch = INTEL if system is not None and system.arch == INTEL else arch
    use, why = choose(backend, lang)
    res = RunResult(sandbox=kind(backend, lang, system, arch), note=why)
    if refused := install_refused(manager, packages, system) or arch_refused(use, arch):
        res.error = refused
        return res
    if not use or not BACKENDS[use].linux:
        res.error = (f"installing tools needs {linux_names()}: this would use {BACKENDS[use].away()}"
                     if use else why or "no sandbox for it")
        return res
    if not box:
        res.error = "this chat has no box to install into"
        return res
    ws = Path(workspace).expanduser()
    ws.mkdir(parents=True, exist_ok=True)
    ws = Path(_real(str(ws)))
    argv = ["sh", "-c", install_command(manager, packages, system)]
    image, program = image_for(lang, system)
    with _box_lock(box, image, arch):
        res = BACKENDS[use].execute(res, image, program, ws / ".install", ws, [], stdin="", network=True,
                                    memory_mb=memory_mb, timeout=max(1.0, min(float(timeout), INSTALL_TIMEOUT)),
                                    as_root=True, caps=ROOT_CAPS, box=box, keep=True, argv=argv,
                                    env=system_env(system), arch=arch, language=lang)
    return res


# ---- the chat's shell: commands that keep their folder and exported variables -------

SHELL_STATE = ".shell"            # in the workspace: cwd and env, from the last command
# Not carried over: what each run sets itself (its sandbox's own), and the run's marker, which
# must stay this run's own (it is how everything the run started is found and stopped).
SHELL_SKIP = ("PWD", "OLDPWD", "SHLVL", "_", "HOME", "PATH", "TMPDIR", "LANG", "LC_ALL", "TERM",
              "PYTHONUNBUFFERED", "PYTHONDONTWRITEBYTECODE", "HOSTNAME")


def shell_script(command: str, save: bool = True, system: "System | None" = None) -> str:
    """`command` as a shell program (bash or POSIX sh) that starts where the last one ended (its folder, the
    variables it exported) and leaves the same for the next (unless `save` is false: a job,
    which must not move the shell while other commands run). The workspace is its HOME, in
    every sandbox, so this needs no path of its own. In `system`, its own variables are not
    carried to other systems, and its after_run ends every command."""
    own = [k for k, _ in system.env] if system is not None else []
    after = f"{system.after_run} >/dev/null 2>&1; " if system is not None and system.after_run else ""
    skip = "|".join(list(SHELL_SKIP) + own) + "|AI_CONSOLE_[A-Z_]*"
    keep = f"""__save() {{ __rc=$?; {after}pwd > "$__st/cwd"; export -p | sed 's/^declare -x /export /' | grep -v -E '^export ({skip})(=|$)' > "$__st/env"; exit $__rc; }}
trap __save EXIT
""" if save else (f"""trap '__rc=$?; {after}exit $__rc' EXIT
""" if after else "")
    return f"""__st="$HOME/{SHELL_STATE}"; mkdir -p "$__st"
if [ -f "$__st/cwd" ] && cd "$(cat "$__st/cwd")" 2>/dev/null; then :; else cd "$HOME"; fi
[ -f "$__st/env" ] && . "$__st/env" 2>/dev/null
{keep}{command}
"""


def shell_cwd(workspace: str) -> str:
    """Where the chat's shell is now, as the commands see it ("~" for the workspace itself)."""
    try:
        cwd = (Path(workspace) / SHELL_STATE / "cwd").read_text(encoding="utf-8").strip()
    except OSError:
        return "~"
    for root in (GUEST_WS, _real(workspace)):
        if cwd == root:
            return "~"
        if cwd.startswith(root + "/"):
            return "~" + cwd[len(root):]
    return cwd


# ---- long jobs: a command that runs in the background (a listener, a scan) -----------

JOB_TIMEOUT = 30 * 60             # default, seconds
MAX_JOB_TIMEOUT = 4 * 3600
MAX_JOB_OUTPUT = 50 << 20         # bytes of output a job may write before it is stopped


@dataclass
class Job:
    id: str
    command: str
    proc: subprocess.Popen
    out: Path                      # its output, as it comes (stdout and stderr together)
    status: Path                   # what the app reads: state, exit code, times
    started: float
    timeout: float
    sandbox: str
    cleanup: list = field(default_factory=list)   # files to remove when it ends (its copy of the box)
    docker_name: str = ""
    stopped: str = ""
    closer: contextlib.ExitStack | None = None    # its network scope's proxy, stopped when it ends
    held: "_Scoped | None" = None
    display: str = ""                              # its virtual display's socket on this Mac (display jobs)


def _job_status(job: Job, state: str, **more) -> None:
    info = {"id": job.id, "command": job.command, "state": state, "sandbox": job.sandbox,
            "started": job.started, "timeout": job.timeout, "pid": job.proc.pid, **more}
    if job.display and state == "running":
        info["display"] = job.display
    tmp = job.status.with_name(job.status.name + ".tmp")
    tmp.write_text(json.dumps(info), encoding="utf-8")
    os.replace(tmp, job.status)


def start_job(job_id: str, command: str, workspace: str, jobs_dir: str, *, box: str = "", backend: str = "auto",
              network: bool = False, root: bool = False, powers=(), timeout: float = JOB_TIMEOUT,
              memory_mb: int = MAX_MEMORY_MB, system: "System | None" = None,
              arch: str = "arm64", hosts=(), network_log: str = "", display: bool = False,
              owner_pid: int = 0) -> tuple[Job | None, str]:
    """Start `command` (bash, in the chat's shell's folder) in the background, in a sandbox of its
    own: (the job, "") or (None, why not). Only in an Apple container or Docker. In an Apple
    container it gets a copy of the chat's box (an APFS clone: free until it writes), so other
    runs in the box don't wait for it; what it changes there is not kept."""
    shell = shell_language(system)
    arch = INTEL if system is not None and system.arch == INTEL else arch
    use, why = choose(backend, shell)
    if not use or not BACKENDS[use].jobs:
        return None, (f"long jobs need {job_names()}: this chat's runs use {BACKENDS[use].title}"
                      if use else why or "no sandbox for it")
    powers, unknown = power_names(powers)
    if unknown:
        return None, f"unknown powers {', '.join(unknown)}"
    if refused := system_refused(use, system) or privileges_refused(use, root, powers) or arch_refused(use, arch):
        return None, refused
    scope, why = scope_for(network, hosts)
    if why:
        return None, why
    if scope is not None and not BACKENDS[use].scoped:
        return None, f"a network scope isn't available in {BACKENDS[use].title} yet"
    if display and not BACKENDS[use].displays:
        return None, f"GUI programs (a display) need an Apple container; this chat's runs use {BACKENDS[use].title}"
    ws = Path(workspace).expanduser()
    ws.mkdir(parents=True, exist_ok=True)
    ws = Path(_real(str(ws)))
    jobs = Path(jobs_dir)
    jobs.mkdir(parents=True, exist_ok=True)
    image, program = image_for(shell, system)
    timeout = max(1.0, min(float(timeout or JOB_TIMEOUT), MAX_JOB_TIMEOUT))
    as_root, caps = run_as(use, root, powers)
    script = ws / f".job-{job_id}.sh"
    script.write_text(shell_script(vdisplay.job_script(command) if display else command, save=False, system=system),
                      encoding="utf-8")
    out = jobs / f"{job_id}.out"
    closer, held, extra = None, None, {}
    shown = ""
    if display:
        # A folder of your own, with a short path (a Unix socket's path is at most 104 bytes).
        where = tempfile.mkdtemp(prefix="qwo-d-")
        shown = str(Path(where) / "display.sock")
        extra["display"] = shown
    if scope is not None:
        closer = contextlib.ExitStack()
        held = closer.enter_context(scoped_proxy(scope, unix=True, network_log=network_log))
        extra = {"proxy": held.proxy}
    if owner_pid and BACKENDS[use].id == "apple":
        extra["owner_pid"] = owner_pid
    cmd, more, name, why = BACKENDS[use].job_command(
        job_id, image, program, script, ws, jobs, as_root=as_root, caps=caps, memory_mb=memory_mb, timeout=timeout,
        network=network if scope is None else False, env=system_env(system), box=box, arch=arch, **extra)
    if why:
        script.unlink(missing_ok=True)
        if closer:
            closer.close()
        if shown:
            shutil.rmtree(Path(shown).parent, ignore_errors=True)
        return None, why
    cleanup = [script, *more] + ([Path(shown)] if shown else [])
    try:
        with open(out, "wb") as sink:
            proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=sink, stderr=subprocess.STDOUT,
                                    start_new_session=True)
    except OSError as e:
        if closer:
            closer.close()
        return None, f"could not start it: {e}"
    job = Job(job_id, command, proc, out, jobs / f"{job_id}.json", time.time(), timeout,
              kind(backend, shell, system, arch), cleanup, name, closer=closer, held=held, display=shown)
    _job_status(job, "running")
    return job, ""


def stop_job(job: Job, why: str = "stopped") -> None:
    """Stop a job (it ends at once; finish_job() then says how)."""
    if job.proc.poll() is not None:
        return
    job.stopped = job.stopped or why
    if job.docker_name:
        with contextlib.suppress(OSError, subprocess.SubprocessError):
            _docker("kill", job.docker_name, timeout=20)
    with contextlib.suppress(OSError):
        os.killpg(job.proc.pid, signal.SIGTERM)        # the helper; its VM goes with it
    try:
        job.proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(OSError):
            os.killpg(job.proc.pid, signal.SIGKILL)


class _Adopted:
    """A job's helper that another code runner started (Codex ends its servers between messages):
    poll() and wait() as a Popen's, by its pid."""

    def __init__(self, pid: int):
        self.pid = pid
        self.returncode = None

    def poll(self):
        if self.returncode is None:
            try:
                os.kill(self.pid, 0)
            except ProcessLookupError:
                self.returncode = 0
            except PermissionError:
                pass
        return self.returncode

    def wait(self, timeout=None):
        deadline = None if timeout is None else time.monotonic() + timeout
        while self.poll() is None:
            if deadline is not None and time.monotonic() > deadline:
                raise subprocess.TimeoutExpired(str(self.pid), timeout)
            time.sleep(0.2)
        return self.returncode


def adopt_job(jobs_dir: str, job_id: str) -> Job | None:
    """A job this code runner didn't start, still running (its status says so and its helper is
    there): to read, look at, stop and finish as if it had."""
    jobs = Path(jobs_dir)
    try:
        info = json.loads((jobs / f"{job_id}.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    pid = int(info.get("pid") or 0)
    if info.get("state") != "running" or pid <= 0 or _Adopted(pid).poll() is not None:
        return None
    return Job(job_id, str(info.get("command", "")), _Adopted(pid), jobs / f"{job_id}.out", jobs / f"{job_id}.json",
               float(info.get("started") or time.time()), float(info.get("timeout") or JOB_TIMEOUT),
               str(info.get("sandbox", "")), [jobs / f"{job_id}.ext4", jobs / f"{job_id}.vm.json"],
               display=str(info.get("display", "")))


def finish_job(job: Job) -> dict:
    """Once it has ended: its last state, written for the app, and its copy of the box removed."""
    code = job.proc.wait()
    vm = {}
    with contextlib.suppress(OSError, ValueError):
        vm = json.loads((job.status.parent / f"{job.id}.vm.json").read_text())
    if "exit_code" in vm:
        code = int(vm["exit_code"])
    if vm.get("timed_out") and not job.stopped:
        job.stopped = f"time limit ({job.timeout / 60:g} min)"
    if vm.get("stopped") and not job.stopped:
        job.stopped = str(vm["stopped"])
    if str(vm.get("error", "")).startswith("stopped: ") and not job.stopped:
        job.stopped = str(vm["error"])[9:]
    state = "stopped" if job.stopped else ("done" if code == 0 else "failed")
    more = {"exit_code": code, "ended": time.time(), "seconds": round(time.time() - job.started, 1)}
    if job.stopped:
        more["why"] = job.stopped
    if vm.get("error"):
        more["error"] = str(vm["error"])[:300]
    for f in job.cleanup:
        with contextlib.suppress(OSError):
            Path(f).unlink()
    if job.display:
        shutil.rmtree(Path(job.display).parent, ignore_errors=True)
    if job.closer is not None:
        job.closer.close()
        job.closer = None
        more["network"] = (job.held.summary if job.held else "") or "it reached nothing"
    _job_status(job, state, **more)
    return dict(more, state=state)


def job_output(job: Job, lines: int = 100) -> str:
    """The last `lines` lines it wrote (the helper's own lines left out)."""
    try:
        with open(job.out, "rb") as f:
            f.seek(0, 2)
            size = f.tell()
            f.seek(max(0, size - 200_000))
            text = f.read().decode("utf-8", errors="replace")
    except OSError:
        return ""
    kept = [ln for ln in text.splitlines() if not ln.startswith("aiconsole-vm:")]
    return "\n".join(kept[-max(1, min(int(lines or 100), 2000)):])


def job_permissions(use: str, sandbox_name: str, *, network: bool, root: bool, powers, timeout: float,
                    system: "System | None" = None, fixed: bool = False, arch: str = "arm64",
                    hosts=()) -> list[dict]:
    """What a job asks for, one line each (as permissions(), plus how long it may run)."""
    lines = permissions(use, sandbox_name, network=network, folder="", root=root, powers=powers, timeout=timeout,
                        system=system, image=image_for(shell_language(system), system)[0], fixed=fixed, arch=arch,
                        hosts=hosts)
    for x in lines:
        if x["label"] == "Limits":
            x["value"] = f"runs in the background for up to {timeout / 60:g} min (Stop ends it), " \
                         f"{MAX_MEMORY_MB} MB of memory"
    return lines


def available() -> bool:
    return sys.platform == "darwin" and os.access(SANDBOX_EXEC, os.X_OK)


# ---- Docker -------------------------------------------------------------------

DOCKER_IMAGES = {                       # language: (image, its program)
    "python":     ("python:3.13-slim", "python3"),
    "javascript": ("node:22-slim", "node"),
    "ruby":       ("ruby:3.3-slim", "ruby"),
    "perl":       ("perl:5-slim", "perl"),
    # (the Python image is Debian too: bash and sh share it, and its box, with Python)
    "bash":       ("python:3.13-slim", "bash"),
    "sh":         ("python:3.13-slim", "sh"),
}


# ---- systems: the Linux a run uses, when it is not the language's own image ------------
#
# Without one, a run uses its language's image (DOCKER_IMAGES: Debian with the language
# ready). With one (the model names it, or the user set it for the chat), every run, shell,
# job and install uses that system's image; its box is its own (box_layer is per image).

STANDARD = "standard"             # the id meaning "the language's own image"
SYSTEMS_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sandbox_systems.json")
USER_SYSTEMS = os.environ.get("AI_CONSOLE_SANDBOX_SYSTEMS", "")   # the user's own, in the data folder
SYSTEM_MANAGERS = ("apt", "apk", "dnf", "zypper", "pacman")
_SYSTEM_ID = re.compile(r"^[a-z0-9][a-z0-9-]{0,31}$")
# An image reference: [registry/]name[:tag][@sha256:digest], nothing that could be an option.
_IMAGE = re.compile(r"^[a-z0-9][a-z0-9._-]*(:[0-9]{1,5})?(/[a-z0-9][a-z0-9._-]*)*(:[A-Za-z0-9_][A-Za-z0-9._-]{0,127})?"
                    r"(@sha256:[0-9a-f]{64})?$")


@dataclass(frozen=True)
class System:
    id: str
    name: str
    image: str
    manager: str                  # its package manager (SYSTEM_MANAGERS)
    source: str                   # where its packages come from, shown before an install
    shell: str = "bash"           # bash, or sh where it has no bash
    about: str = ""
    own: bool = False             # one of the user's (sandbox_systems.json in the data folder)
    arch: str = "arm64"           # x86_64: its image has only an Intel variant (run through Rosetta)
    env: tuple = ()               # ((NAME, value), ...) every run in it gets
    needs: tuple = ()             # packages it must have (installed with its manager) before a run
    after_install: str = ""       # a command run as root after each install in it ({uid}, {gid}: yours)
    after_run: str = ""           # a command each shell command and job in it ends with
    plugin: str = ""              # the plugin it comes from (its name), if one does


PLUGIN_DIRS: list[str] = []       # the plugins that are on and give the code runner something (--plugin)


def plugin_contributions(kind: str) -> list[tuple[str, dict]]:
    """(plugin name, contribution) of one kind (version 1) from each plugin in PLUGIN_DIRS. The app
    checked the plugins (pinned, on) before passing them; this only reads them."""
    out = []
    for d in PLUGIN_DIRS:
        with contextlib.suppress(OSError, ValueError, AttributeError, TypeError):
            m = json.loads((Path(d) / "plugin.json").read_text(encoding="utf-8"))
            for c in m.get("contributes", []):
                if isinstance(c, dict) and c.get("kind") == kind and int(c.get("version", 1)) == 1:
                    out.append((str(m.get("name") or m.get("id") or d)[:60], c))
    return out


def _load_systems(path: str, own: bool) -> tuple[list[System], list[str]]:
    """The systems in one file, and what was wrong with any left out."""
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except FileNotFoundError:
        return [], []
    except (OSError, ValueError) as e:
        return [], [f"{path}: {e}"]
    return _parse_systems(data.get("systems", []) if isinstance(data, dict) else [], own)


def _parse_systems(entries, own: bool, plugin: str = "") -> tuple[list[System], list[str]]:
    """The systems in a list of entries, and what was wrong with any left out."""
    found, bad = [], []
    for x in entries:
        if not isinstance(x, dict):
            continue
        sid, image = str(x.get("id", "")).strip().lower(), str(x.get("image", "")).strip()
        manager, shell = str(x.get("manager", "")).strip().lower(), str(x.get("shell", "bash")).strip().lower()
        arch = ARCH_ALIASES.get(str(x.get("arch", "")).strip().lower(), "?")
        why = ("its id must be lowercase letters, digits and -" if not _SYSTEM_ID.match(sid) or sid == STANDARD
               else "its image is not an image reference" if not _IMAGE.match(image)
               else f"its manager must be one of {', '.join(SYSTEM_MANAGERS)}" if manager not in SYSTEM_MANAGERS
               else "its shell must be bash or sh" if shell not in ("bash", "sh")
               else "its arch must be arm64 or x86_64" if arch == "?" else "")
        env = x.get("env") or {}
        needs = x.get("needs") or []
        extra = {k: str(x.get(k) or "") for k in ("after_install", "after_run")}
        why = why or ("its env must be NAME: value, NAMEs in capitals" if not isinstance(env, dict) or not all(
                          re.match(r"^[A-Z_][A-Z0-9_]{0,40}$", str(k)) and "\n" not in str(v) and len(str(v)) < 300
                          for k, v in env.items())
                      else "its needs must be plain package names" if not isinstance(needs, list) or not all(
                          _PLAIN.match(str(n)) for n in needs)
                      else "after_install and after_run must be one line each" if any(
                          "\n" in v or len(v) > 500 for v in extra.values()) else "")
        if why:
            bad.append(f"{sid or '?'}: {why}")
            continue
        found.append(System(sid, str(x.get("name") or sid)[:60], image, manager,
                            str(x.get("source") or f"the package servers {image} is set up for")[:120],
                            shell, str(x.get("about", ""))[:300], own, arch,
                            tuple((str(k), str(v)) for k, v in env.items()), tuple(map(str, needs)),
                            extra["after_install"], extra["after_run"], plugin))
    return found, bad


def systems() -> dict[str, System]:
    """Every system there is: the app's own (sandbox_systems.json next to this file), then the
    plugins' (PLUGIN_DIRS), then the user's, which may add more or replace one by its id."""
    out: dict[str, System] = {}
    for s in _load_systems(SYSTEMS_FILE, False)[0]:
        out[s.id] = s
    for name, c in plugin_contributions("system"):
        entry = dict(c.get("system") or {}, id=c.get("id", ""))
        for s in _parse_systems([entry], False, name)[0]:
            out[s.id] = s
    if USER_SYSTEMS:
        for s in _load_systems(USER_SYSTEMS, True)[0]:
            out[s.id] = s
    return out


def find_system(name: str) -> tuple[System | None, str]:
    """(the system, "") for an id or name; (None, "") for none or "standard"; (None, why) if unknown."""
    key = (name or "").strip().lower()
    if not key or key == STANDARD:
        return None, ""
    there = systems()
    if key in there:
        return there[key], ""
    for s in there.values():
        if key == s.name.lower():
            return s, ""
    return None, f"no system {name!r}: the ones there are: {', '.join([STANDARD] + list(there))}"


# ---- emulation: other CPUs' programs -----------------------------------------------------
#
# x86_64: a system's Intel variant, run through Rosetta (Apple's, in the VM: Apple containers
# only, once Rosetta is installed on this Mac). Its box is its own. Other CPUs (ARM 32-bit,
# MIPS, RISC-V, PowerPC ...) run through QEMU's user mode, a program the model installs in
# the box (qemu-user) and runs as `qemu-<cpu> ./program`: nothing for the sandbox to do.

NATIVE = "arm64"
INTEL = "x86_64"
ARCH_ALIASES = {"": NATIVE, "arm64": NATIVE, "aarch64": NATIVE, "native": NATIVE,
                "x86_64": INTEL, "amd64": INTEL, "x86-64": INTEL, "x64": INTEL, "intel": INTEL}
_rosetta_seen: tuple[float, str] = (0.0, "")


def rosetta_state() -> str:
    """"installed", "not installed" or "unsupported" (the helper is asked once a minute at most)."""
    global _rosetta_seen
    if not VM_HELPER or not os.access(VM_HELPER, os.X_OK):
        return "unsupported"
    if not (time.monotonic() - _rosetta_seen[0] < 60 and _rosetta_seen[1]):
        try:
            out = subprocess.run([VM_HELPER, "rosetta"], capture_output=True, text=True, timeout=10).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            out = ""
        _rosetta_seen = (time.monotonic(), out if out in ("installed", "not installed") else "unsupported")
    return _rosetta_seen[1]


def pick_arch(asked: str, system: "System | None" = None) -> tuple[str, str]:
    """(the CPU a run is for, why it can't be ("" if it can)): this Mac's own (arm64) unless
    asked for x86_64, or the system has only an Intel variant."""
    key = (asked or "").strip().lower()
    if key not in ARCH_ALIASES:
        return NATIVE, (f"unknown arch {asked!r}: arm64 (this Mac's own) or x86_64 (Intel, through Rosetta). "
                        "For other CPUs install qemu-user and run the program with qemu-<cpu>")
    arch = ARCH_ALIASES[key]
    if system is not None and system.arch == INTEL:
        if key and arch != INTEL:
            return INTEL, f"{system.name} is Intel (x86_64) only"
        return INTEL, ""
    return arch, ""


def arch_refused(use: str, arch: str) -> str:
    """Why an Intel run can't run in sandbox `use` ("" if it can)."""
    if arch != INTEL:
        return ""
    b = backend(use)
    if not b.intel:
        names = " or ".join(x.name for x in BACKENDS.values() if x.intel) or "a sandbox that can"
        return f"Intel (x86_64) programs need {names}, with Rosetta: this run would use {b.title}"
    return b.intel_refused()


def arch_line(arch: str) -> dict:
    return {"label": "CPU", "warn": False,
            "value": "Intel (x86_64), emulated by Rosetta: slower than this Mac's own" if arch == INTEL
            else "this Mac's own (arm64)"}


# ---- switches: emulation the user turns on (Settings › Sandbox) --------------------------
#
# Each is off until the user turns it on, as each downloads a lot and runs code a different way.
# They are described in sandbox_switches.json (which the app reads too): what each allows, the
# CPU whose runs and systems need it (intel), the packages whose install needs it (cpus: QEMU's
# user mode, box64, FEX; windows: Wine), and the switches it needs on. mcp_sandbox.py sets
# EXTRAS_ON from the app's --extras, and refuses runs and installs that need one that is off.
# An install is what it gates: it does not stop a run that has the network from fetching an
# emulator itself. More files can be added to SWITCH_FILES (a plugin's, docs/plugins.md).

SWITCH_FILES = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "sandbox_switches.json")]
EXTRAS_ON: set[str] = set()
EXTRAS_WHERE = "Settings › Sandbox"
_SWITCH_ID = re.compile(r"^[a-z0-9][a-z0-9-]{0,31}$")


def switches() -> dict[str, dict]:
    """Every switch there is, by id, from SWITCH_FILES (a later file's replaces an earlier one's)."""
    out: dict[str, dict] = {}
    found = []
    for path in SWITCH_FILES:
        with contextlib.suppress(OSError, ValueError, AttributeError):
            found += json.loads(Path(path).read_text(encoding="utf-8")).get("switches", [])
    found += [dict(c, plugin=name) for name, c in plugin_contributions("switch")]   # the plugins' (PLUGIN_DIRS)
    for sw in found:
        if isinstance(sw, dict) and _SWITCH_ID.match(str(sw.get("id", ""))) and sw.get("name"):
            out[sw["id"]] = sw
    return out


def parse_extras(text: str) -> set[str]:
    """The switches on in "intel,cpus": known ones only, and each only with those it requires."""
    known = switches()
    on = {e.strip().lower() for e in (text or "").split(",")} & set(known)
    while bad := {e for e in on if not set(known[e].get("requires", [])) <= on}:
        on -= bad
    return on


def _package_name(p: str) -> str:
    return re.split(r"[=<>~!@\[]", str(p), maxsplit=1)[0].lower()


def _matches(sw: dict, name: str) -> bool:
    return (any(fnmatch.fnmatchcase(name, pat) for pat in sw.get("packages", []))
            and not any(fnmatch.fnmatchcase(name, pat) for pat in sw.get("except", [])))


def system_extras(system: "System | None") -> list[str]:
    """The switches a system needs: one for its CPU (intel, if it is Intel only), and one for
    any package it needs (windows, if it needs Wine)."""
    if system is None:
        return []
    return [i for i, sw in switches().items()
            if (sw.get("arch") and sw["arch"] == system.arch)
            or any(_matches(sw, _package_name(n)) for n in system.needs)]


def package_extras(manager: str, packages) -> list[str]:
    """The switches installing these packages needs (a system's own package manager only: pip
    and npm have no emulators or Wine)."""
    if manager in ("pip", "npm"):
        return []
    names = [_package_name(p) for p in packages]
    return [i for i, sw in switches().items() if any(_matches(sw, n) for n in names)]


def extras_refused(need) -> str:
    """Why something needing these switches can't go ("" if they are all on)."""
    off = [e for e in dict.fromkeys(need) if e not in EXTRAS_ON]
    if not off:
        return ""
    names = switches()
    what = " and ".join(names[e]["name"] if e in names else e for e in off)
    return (f"{what} are turned off in this app: the user can turn them on in {EXTRAS_WHERE} "
            "(then start the chat again). Tell the user if the task needs them")


def arch_extras(arch: str) -> list[str]:
    """The switches runs for this CPU need (intel for x86_64; none for this Mac's own)."""
    return [i for i, sw in switches().items() if sw.get("arch") and sw["arch"] == arch]


def run_extras_refused(system: "System | None", arch: str) -> str:
    """Why a run in this system, for this CPU, can't go ("" if the extras it needs are on)."""
    return extras_refused(system_extras(system) + arch_extras(arch))


def image_for(lang: str, system: System | None = None) -> tuple[str, str]:
    """(image, program) a run of `lang` uses: the language's own image, or the system's."""
    image, program = DOCKER_IMAGES[lang]
    return (image, program) if system is None else (system.image, program)


def system_env(system: "System | None") -> list[str]:
    """NAME=value for each variable the system's runs get."""
    return [f"{k}={v}" for k, v in system.env] if system is not None else []


def shell_language(system: System | None) -> str:
    """What the chat's shell and jobs run with: bash, or sh in a system without bash."""
    return "sh" if system and system.shell == "sh" else "bash"


def image_ref(image: str) -> str:
    """`image` as a full reference, as Apple's library wants it: docker.io/library/debian:stable-slim."""
    first = image.split("/")[0]
    if "/" in image and ("." in first or ":" in first or first == "localhost"):
        ref = image
    elif "/" in image:
        ref = "docker.io/" + image
    else:
        ref = "docker.io/library/" + image
    if "@" not in ref and ":" not in ref.rsplit("/", 1)[-1]:
        ref += ":latest"
    return ref


def system_line(system: System | None, image: str, fixed: bool = False) -> dict:
    """The card's System line."""
    name = f"{system.name} ({image})" if system else f"standard: Debian with the language ready ({image})"
    return {"label": "System", "warn": False,
            "value": name + (" · set for this chat by you" if fixed else "")}


VM_HELPER = os.environ.get("AI_CONSOLE_VM_HELPER", "")   # aiconsole-vm (set by mcp_sandbox.py)
VM_DIR = os.environ.get("AI_CONSOLE_VM_DIR", "")         # its kernel and image store
_apple_seen: tuple[float, str] = (0.0, "")


def vm_kernel() -> dict:
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "vm_kernel.json"), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def apple_state() -> str:
    """"ready", "not set up" (the kernel is not downloaded yet), "unsupported" (not macOS 26+ on
    Apple silicon) or "missing" (no helper). The helper is asked once a minute at most."""
    global _apple_seen
    if not VM_HELPER or not os.access(VM_HELPER, os.X_OK):
        return "missing"
    if not (time.monotonic() - _apple_seen[0] < 60 and _apple_seen[1]):
        try:
            ok = subprocess.run([VM_HELPER, "check"], capture_output=True, text=True, timeout=10).stdout.strip() == "ok"
        except (OSError, subprocess.SubprocessError):
            ok = False
        _apple_seen = (time.monotonic(), "ok" if ok else "unsupported")
    if _apple_seen[1] != "ok":
        return "unsupported"
    kernel = vm_kernel().get("file", "")
    return "ready" if VM_DIR and kernel and os.path.isfile(os.path.join(VM_DIR, kernel)) else "not set up"


DOCKER_PATHS = ["/usr/local/bin", "/opt/homebrew/bin", "/Applications/Docker.app/Contents/Resources/bin"]
_docker_seen: tuple[float, str] = (0.0, "")


def docker_cli() -> str | None:
    override = os.environ.get("AI_CONSOLE_DOCKER")
    if override:
        return override
    return shutil.which("docker", path=os.pathsep.join(DOCKER_PATHS + os.environ.get("PATH", "").split(os.pathsep)))


def docker_state() -> str:
    """"running", "stopped" (installed, not running) or "missing". Asked at most every 10 s."""
    global _docker_seen
    if time.monotonic() - _docker_seen[0] < 10 and _docker_seen[1]:
        return _docker_seen[1]
    cli = docker_cli()
    state = "missing"
    if cli:
        try:
            r = subprocess.run([cli, "info", "--format", "{{.ServerVersion}}"], capture_output=True, text=True,
                               timeout=8)
            state = "running" if r.returncode == 0 and r.stdout.strip() else "stopped"
        except (OSError, subprocess.SubprocessError):
            state = "stopped"
    _docker_seen = (time.monotonic(), state)
    return state


# ---- the sandboxes, behind one interface -------------------------------------------------
#
# Each place a run can go is a Backend: macOS Seatbelt (on this Mac itself), Docker (a container
# in Docker's Linux VM) and Apple containers (a small Linux VM for each run, through the
# aiconsole-vm helper). choose() picks one; run(), install() and start_job() hand the work to it,
# and what a run may ask for (systems, root and powers, Intel) goes by what the backend can do,
# not by its name. A sandbox from a plugin (docs/plugins.md, "sandbox-backend") will be one more.

class Backend:
    id = ""
    title = ""                  # on cards and in messages: "Docker"
    name = ""                   # in "needs ...": "Docker", "an Apple container"
    isolation = "process"       # "vm", "container" or "process"
    linux = False               # runs Linux images: systems, the box, installs, jobs, root and powers
    intel = False               # can run Intel (x86_64) programs
    powers_need_root = False    # gives powers only to root (so asking for one means root)
    where = ""                  # said after its title when it can't do something: ", which runs ..."
    root_warning = ""           # shown on a card that runs as root in it (and such a run always asks)
    executes = True             # runs through execute() (Seatbelt runs in run() itself)
    jobs = False                # can run background jobs (start_job)
    scoped = False              # can hold a run to a network scope (netscope.py), through the proxy
    displays = False            # can give a job a virtual display (display.py) for GUI programs
    plugin = ""                 # the plugin it comes from (its name), for a plugin's sandbox

    def state(self) -> str:
        return "ready"

    def ready(self, state: str) -> bool:
        return state == "ready"

    def unready(self, state: str) -> str:
        """Why it can't run, when it is the one the user chose."""
        return f"{self.title} can't run here ({state})"

    def skipped(self, state: str) -> str:
        """What Automatic says when it passes this one by ("" to say nothing)."""
        return ""

    def has_language(self, lang: str) -> bool:
        return lang in DOCKER_IMAGES

    def language_refused(self, language: str) -> str:
        return f"{self.title} can't run {language!r} here: it has {', '.join(DOCKER_IMAGES)}"

    def label(self, lang: str, system: "System | None", arch: str) -> str:
        return f"{self.title} · {image_for(lang, system)[0]}"

    def away(self) -> str:
        return self.title + self.where

    def intel_refused(self) -> str:
        """Why an Intel run can't go now, in one that can run them ("" if it can)."""
        return ""

    # A Linux backend's runs (run(), install(), start_job()):
    def in_box(self, box: str, image: str, arch: str) -> bool:
        return False

    def run_lock(self, box: str, image: str, arch: str):
        return contextlib.nullcontext()

    def execute(self, res: RunResult, image: str, program: str, script: Path, ws: Path, writable: list[str],
                *, arch: str, **how) -> RunResult:
        raise NotImplementedError

    def job_command(self, job_id: str, image: str, program: str, script: Path, ws: Path, jobs: Path, *,
                    as_root: bool, caps: list[str], memory_mb: int, timeout: float, network: bool, env,
                    box: str, arch: str) -> tuple[list[str], list[Path], str, str]:
        """(the command that runs the job, files to remove after it, a container name to stop it
        by, why it can't start ("" if it can))."""
        raise NotImplementedError


class SeatbeltBackend(Backend):
    id, title, name, where = "seatbelt", "macOS Seatbelt", "macOS Seatbelt", ", which runs on your Mac itself"
    executes = False
    scoped = True

    def has_language(self, lang: str) -> bool:
        return True                             # run() says so if this Mac has no such interpreter

    def label(self, lang: str, system: "System | None", arch: str) -> str:
        return "macOS Seatbelt" if available() else "none"


class DockerBackend(Backend):
    id, title, name = "docker", "Docker", "Docker"
    isolation, linux, powers_need_root, jobs = "container", True, True, True
    root_warning = ("root in Docker is a weaker wall: every container shares Docker's one Linux VM, "
                    "and Docker Desktop shares your /Users folder with that VM")

    def state(self) -> str:
        return docker_state()

    def ready(self, state: str) -> bool:
        return state == "running"

    def unready(self, state: str) -> str:
        return ("Docker is not running: start Docker Desktop, or set the code runner's sandbox to "
                "Automatic in Settings" if state == "stopped" else "Docker is not installed")

    def skipped(self, state: str) -> str:
        return "Docker is not running" if state == "stopped" else ""

    def in_box(self, box: str, image: str, arch: str) -> bool:
        return _docker_has(docker_box_tag(box, image))

    def execute(self, res, image, program, script, ws, writable, *, arch, **how):
        how.pop("language", None)
        return _run_docker(res, image, program, script, ws, writable, **how)

    def job_command(self, job_id, image, program, script, ws, jobs, *, as_root, caps, memory_mb, timeout,
                    network, env, box, arch):
        name = "aiconsole-job-" + uuid.uuid4().hex[:12]
        tag = docker_box_tag(box, image) if box else ""
        start_from = tag if tag and _docker_has(tag) else image
        if not _docker_has(image) and start_from == image:
            pulled = _docker("pull", image, timeout=900)
            if pulled.returncode != 0:
                return [], [], "", f"Docker could not get the image {image}"
        cmd = [docker_cli() or "docker", "run", "--name", name, "--rm",
               "--network", "bridge" if network else "none",
               "--read-only", "--tmpfs", "/tmp:rw,size=256m",
               "--user", "0:0" if as_root else f"{os.getuid()}:{os.getgid()}",
               "--cap-drop", "ALL", *[a for c in caps for a in ("--cap-add", c)],
               "--security-opt", "no-new-privileges", "--pids-limit", str(MAX_PROCESSES),
               "--memory", f"{memory_mb}m", "--memory-swap", f"{memory_mb}m", "--cpus", "2",
               "-v", f"{ws}:{GUEST_WS}", "-w", GUEST_WS,
               "-e", f"HOME={GUEST_WS}", "-e", "TMPDIR=/tmp", "-e", "LANG=C.UTF-8", "-e", "TERM=dumb",
               *[a for e in env for a in ("-e", e)],
               start_from, "timeout", "-s", "KILL", str(int(timeout)), program, _in_guest(script, ws)]
        return cmd, [], name, ""


class AppleBackend(Backend):
    id, title, name = "apple", "Apple container", "an Apple container"
    isolation, linux, intel, jobs, scoped, displays = "vm", True, True, True, True, True

    def state(self) -> str:
        return apple_state()

    def unready(self, state: str) -> str:
        return {"not set up": "Apple containers are not set up yet: Set up, in the chat's Run code section",
                "unsupported": "Apple containers need macOS 26 or later on Apple silicon",
                "missing": "this copy of the app has no Apple container helper"}.get(state, super().unready(state))

    def skipped(self, state: str) -> str:
        return "Apple containers are not set up" if state == "not set up" else ""

    def language_refused(self, language: str) -> str:
        return f"Apple containers can't run {language!r} here: they have {', '.join(DOCKER_IMAGES)}"

    def label(self, lang: str, system: "System | None", arch: str) -> str:
        return super().label(lang, system, arch) + (" (Intel, through Rosetta)" if arch == INTEL else "")

    def intel_refused(self) -> str:
        state = rosetta_state()
        if state == "not installed":
            return ("Rosetta is not installed on this Mac, so Intel programs can't run: the user can install it "
                    "in Terminal with: softwareupdate --install-rosetta")
        if state != "installed":
            return "this Mac can't run Intel programs in its containers (no Rosetta)"
        return ""

    def in_box(self, box: str, image: str, arch: str) -> bool:
        return box_layer(box, image, arch).exists()

    def run_lock(self, box: str, image: str, arch: str):
        return _box_lock(box, image, arch)

    def execute(self, res, image, program, script, ws, writable, *, arch, **how):
        how.pop("language", None)
        return _run_apple(res, image, program, script, ws, writable, arch=arch, **how)

    def job_command(self, job_id, image, program, script, ws, jobs, *, as_root, caps, memory_mb, timeout,
                    network, env, box, arch, proxy=None, display="", owner_pid=0):
        k = vm_kernel()
        cmd = [VM_HELPER, "run", "--root", str(Path(VM_DIR) / "store"), "--kernel", str(Path(VM_DIR) / k["file"]),
               "--init", k["init_image"], "--image", image_ref(image),
               "--workdir", GUEST_WS, "--workspace", str(ws),
               "--uid", "0" if as_root else str(os.getuid()), "--gid", "0" if as_root else str(os.getgid()),
               *[a for c in caps for a in ("--cap", c)], "--memory", str(memory_mb), "--cpus", "2",
               *(["--platform", "linux/amd64"] if arch == INTEL else []),
               "--timeout", f"{timeout:g}", "--status", str(jobs / f"{job_id}.vm.json"),
               "--env", f"HOME={GUEST_WS}", "--env", "TMPDIR=/tmp", "--env", "LANG=C.UTF-8",
               "--env", "PYTHONUNBUFFERED=1", "--env", "TERM=dumb",
               *[a for e in env for a in ("--env", e)]]
        if network:
            cmd += ["--network"]
        if proxy is not None:
            cmd += guest_proxy_args(proxy)
        if display:
            cmd += ["--socket-out", f"{vdisplay.GUEST_SOCKET}:{display}"]
        # It outlives the code runner (Codex ends its servers between messages), not QwO; the Stop
        # button reaches it even when no code runner is there to pass it on.
        if owner_pid:
            cmd += ["--owner-pid", str(owner_pid)]
        cmd += ["--stop-file", str(jobs / f"{job_id}.stop")]
        cleanup = []
        layer = box_layer(box, image, arch) if box else None
        if layer and layer.exists():
            copy = jobs / f"{job_id}.ext4"
            if subprocess.run(["/bin/cp", "-c", str(layer), str(copy)], capture_output=True).returncode == 0:
                cmd += ["--layer", str(copy)]
                cleanup.append(copy)
        cmd += ["--", *(guest_forwarder() if proxy is not None else []), program, _in_guest(script, ws)]
        cleanup.append(jobs / f"{job_id}.vm.json")
        return cmd, cleanup, "", ""


SDK_DIR = os.environ.get("AI_CONSOLE_SDK_DIR", "")      # aiconsole_plugin (set by mcp_sandbox.py --sdk)
PLUGIN_JOB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plugin_job.py")
ISOLATION_WORDS = {"vm": "a virtual machine", "container": "a container", "process": "a process on this Mac"}


def files_digest(folder: str | os.PathLike) -> str:
    """One digest of a plugin's files, as the app computes it (Plugins.h filesDigest): the SHA-256 of
    "<path>:<sha256>\\n" for every file, in order of path; links, .DS_Store and .git left out."""
    root = Path(folder)
    files = []
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        rel_dir = Path(dirpath).relative_to(root)
        dirnames[:] = [d for d in dirnames if not (rel_dir == Path(".") and d == ".git")]
        for name in filenames:
            p = Path(dirpath) / name
            if name == ".DS_Store" or p.is_symlink() or not p.is_file():
                continue
            h = hashlib.sha256()
            with open(p, "rb") as f:
                for chunk in iter(lambda: f.read(1 << 20), b""):
                    h.update(chunk)
            files.append((p.relative_to(root).as_posix(), h.hexdigest()))
    digest = hashlib.sha256()
    for rel, sha in sorted(files):
        digest.update(f"{rel}:{sha}\n".encode())
    return digest.hexdigest()


class PluginBackend(Backend):
    """A plugin's sandbox (docs/plugin-protocol.md section 7): its program runs the code. The code
    runner starts that program itself, once, and keeps it while it lives (and again if it died).
    The app passes only those that passed the probes for the plugin's files as they are."""

    jobs = True

    def __init__(self, spec: dict, plugin_dir: str, data_dir: str, plugin_name: str, plugin_id: str):
        self.id = str(spec["id"])
        self.title = str(spec.get("title") or self.id)[:40]
        self.name = str(spec.get("name") or self.title)[:40]
        self.isolation = spec.get("isolation") if spec.get("isolation") in ISOLATION_WORDS else "process"
        self.linux, self.intel = bool(spec.get("linux")), bool(spec.get("intel"))
        self.root_warning = str(spec.get("root_warning") or "")[:300]
        self.languages = {language_name(x) for x in spec.get("languages") or [] if isinstance(x, str)}
        self.plugin, self.plugin_id = plugin_name, plugin_id
        self.dir, self.data = plugin_dir, data_dir
        self.where = f", from the {plugin_name} plugin"
        self._client = None
        self._why = ""
        self._lock = threading.Lock()
        self.digest = ""                 # its files' digest when it passed the probes (--backend-digest)

    def client(self):
        """Its program, started (and its handshake done) if it isn't running: only if its files are
        still those that passed the probes."""
        with self._lock:
            if self._client is not None and self._client.alive:
                return self._client
            if self.digest and files_digest(self.dir) != self.digest:
                raise RuntimeError("its files changed since it passed the checks: Check it again in Settings → "
                                   "Sandbox")
            if SDK_DIR and SDK_DIR not in sys.path:
                sys.path.insert(0, SDK_DIR)
            from aiconsole_plugin.client import ProgramClient   # noqa: PLC0415 (only with a plugin's sandbox)
            c = ProgramClient(self.dir, data_dir=self.data, sdk_path=SDK_DIR or None)
            c.initialize(permissions=[], settings={}, kinds={"sandbox-backend": [1]}, events=[])
            self._client = c
            return c

    def close(self) -> None:
        with self._lock:
            if self._client is not None:
                with contextlib.suppress(Exception):
                    self._client.close()
                self._client = None

    def state(self) -> str:
        try:
            r = self.client().backend_state(self.id)
        except Exception as e:  # noqa: BLE001 - whatever stopped its program, it can't run now
            self._why = f"its program didn't start or answer: {e}"
            return "unavailable"
        state = str(r.get("state", "")) if isinstance(r, dict) else ""
        self._why = str(r.get("why", "")) if isinstance(r, dict) else ""
        return state or "unavailable"

    def unready(self, state: str) -> str:
        return f"{self.title} (the {self.plugin} plugin's sandbox) can't run now: {self._why or state}"

    def has_language(self, lang: str) -> bool:
        return lang in DOCKER_IMAGES if self.linux else lang in self.languages

    def language_refused(self, language: str) -> str:
        have = sorted(DOCKER_IMAGES) if self.linux else sorted(self.languages)
        return f"{self.title} can't run {language!r}: it runs {', '.join(have) or 'nothing'}"

    def label(self, lang: str, system: "System | None", arch: str) -> str:
        image = f" · {image_for(lang, system)[0]}" if self.linux else ""
        return f"{self.title}{image} (the {self.plugin} plugin's)"

    def _box(self, box: str) -> str:
        """Its part of the chat's box: a folder of its own there (Reset box deletes it all)."""
        if not box:
            return ""
        d = Path(box) / f"plugin-{self.id}"
        d.mkdir(parents=True, exist_ok=True)
        return str(d)

    def in_box(self, box: str, image: str, arch: str) -> bool:
        return bool(box)

    def run_lock(self, box: str, image: str, arch: str):
        return _box_lock(box, f"plugin-{self.id}", arch) if box else contextlib.nullcontext()

    def params(self, image: str, program: str, script: Path, ws: Path, writable: list[str], *, arch: str,
               language: str = "", stdin: str = "", network: bool = False, memory_mb: int = MAX_MEMORY_MB,
               timeout: float = DEFAULT_TIMEOUT, as_root: bool = False, caps=(), box: str = "", keep: bool = False,
               argv=None, env=()) -> dict:
        """backend/run's params (docs/plugin-protocol.md section 7)."""
        return {"run": uuid.uuid4().hex, "backend": self.id, "language": language, "image": image,
                "program": program, "script": str(script), "argv": list(argv or []), "workspace": str(ws),
                "writable": list(writable), "stdin": stdin, "network": bool(network), "memory_mb": int(memory_mb),
                "timeout": float(timeout), "as_root": bool(as_root), "caps": list(caps), "box": self._box(box),
                "keep": bool(keep), "env": list(env), "arch": arch}

    def execute(self, res, image, program, script, ws, writable, *, arch, **how):
        params = self.params(image, program, script, ws, writable, arch=arch, **how)
        start = time.monotonic()
        try:
            r = self.client().backend_run(params)
        except Exception as e:  # noqa: BLE001 - its program stopped, timed out, or refused
            res.error = f"the {self.plugin} plugin's sandbox couldn't run it: {e}"
            return res
        if not isinstance(r, dict):
            res.error = f"the {self.plugin} plugin's sandbox gave no result"
            return res
        res.exit_code = r.get("exit_code") if isinstance(r.get("exit_code"), int) else None
        res.stdout = str(r.get("stdout") or "")[:MAX_OUTPUT]
        res.stderr = str(r.get("stderr") or "")[:MAX_OUTPUT]
        res.stopped = str(r.get("stopped") or "")[:300]
        res.error = str(r.get("error") or "")[:2000]
        res.seconds = float(r.get("seconds") or (time.monotonic() - start))
        if r.get("note"):
            res.note = (res.note + "; " if res.note else "") + str(r["note"])[:300]
        return res

    def job_command(self, job_id, image, program, script, ws, jobs, *, as_root, caps, memory_mb, timeout,
                    network, env, box, arch):
        # A helper that starts the plugin's program for the job, and writes its output as it comes.
        spec = jobs / f"{job_id}.plugin.json"
        spec.write_text(json.dumps({
            "plugin_dir": self.dir, "data_dir": self.data, "sdk": SDK_DIR, "status": str(jobs / f"{job_id}.vm.json"),
            "digest": self.digest,
            "params": self.params(image, program, script, ws, [], arch=arch, language=shell_language(None),
                                  network=network, memory_mb=memory_mb, timeout=timeout, as_root=as_root, caps=caps,
                                  box=box, env=env)}), encoding="utf-8")
        return [sys.executable, "-I", PLUGIN_JOB, str(spec)], [spec, jobs / f"{job_id}.vm.json"], "", ""


def register_plugin_backend(entry: str, plugin_data: str) -> str:
    """Add a plugin's sandbox, from mcp_sandbox.py's --backend-plugin "<id>=<plugin folder>": "" if
    it was added, else why not."""
    backend_id, _, folder = entry.partition("=")
    try:
        manifest = json.loads((Path(folder) / "plugin.json").read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return f"{entry}: can't read its plugin.json ({e})"
    spec = next((c for c in manifest.get("contributes", []) if isinstance(c, dict)
                 and c.get("kind") == "sandbox-backend" and c.get("id") == backend_id), None)
    if spec is None:
        return f"{entry}: its plugin has no sandbox-backend {backend_id}"
    if backend_id in BACKENDS or backend_id in ("auto", "standard"):
        return f"{entry}: {backend_id} is taken"
    plugin_id = str(manifest.get("id", ""))
    BACKENDS[backend_id] = PluginBackend(spec, folder, str(Path(plugin_data) / plugin_id),
                                         str(manifest.get("name") or plugin_id)[:60], plugin_id)
    return ""


def job_names() -> str:
    """"an Apple container or Docker": the backends that can run background jobs."""
    return " or ".join(b.name for b in BACKENDS.values() if b.jobs)


BACKENDS: dict[str, Backend] = {b.id: b for b in (AppleBackend(), DockerBackend(), SeatbeltBackend())}
AUTO_ORDER = ["apple", "docker", "seatbelt"]     # Automatic tries them in this order


def backend(use: str) -> Backend:
    """The backend called `use` (Seatbelt for none: where a run that can't go would have gone)."""
    return BACKENDS.get(use) or BACKENDS["seatbelt"]


def linux_names() -> str:
    """"an Apple container or Docker": the backends that run Linux images."""
    return " or ".join(b.name for b in BACKENDS.values() if b.linux)


def choose(backend: str, language: str) -> tuple[str, str]:
    """Which sandbox runs `language`: (a BACKENDS id, why it isn't a stronger one), or ("", why it
    can't run). `backend` is the user's choice: one of BACKENDS, or "auto" (AUTO_ORDER)."""
    lang = language_name(language)
    if backend in BACKENDS:
        b = BACKENDS[backend]
        state = b.state()
        if not b.ready(state):
            return "", b.unready(state)
        if not b.has_language(lang):
            return "", b.language_refused(language)
        return b.id, ""
    if backend != "auto":
        return "", (f"the sandbox chosen in Settings ({backend}) can't be used now: its plugin is off, or "
                    "hasn't passed the checks (Settings → Sandbox)")
    passed, no_image = [], False
    for b in (BACKENDS[i] for i in AUTO_ORDER):
        state = b.state()
        if b.ready(state):
            if b.has_language(lang):
                why = f"the containers have no image for {lang}" if no_image else "; ".join(passed)
                return b.id, why
            no_image = True
        elif why := b.skipped(state):
            passed.append(why)
    return "", "; ".join(passed) or "no sandbox for it"


def kind(backend: str = "seatbelt", language: str = "python", system: "System | None" = None,
         arch: str = "arm64") -> str:
    """The sandbox a run would use, by name: "Docker · python:3.13-slim", "macOS Seatbelt"."""
    use, _ = choose(backend, language)
    return BACKENDS[use].label(language_name(language), system, arch) if use else "none"


def language_name(language: str) -> str:
    lang = (language or "").strip().lower()
    return ALIASES.get(lang, lang)


def program_for(language: str) -> str | None:
    """The interpreter for `language`, or None if there is none on this Mac."""
    lang = language_name(language)
    if lang not in LANGUAGES:
        return None
    how = LANGUAGES[lang][1]
    if how == "python":
        return sys.executable                    # the app's Python: the packages it has
    if how.startswith("/"):
        return how if os.access(how, os.X_OK) else None
    return shutil.which(how, path=os.pathsep.join(SEARCH_PATH + os.environ.get("PATH", "").split(os.pathsep)))


def languages() -> list[str]:
    return [lang for lang in LANGUAGES if program_for(lang)]


# ---- the profile ------------------------------------------------------------

def _q(path: str) -> str:
    return '"' + path.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _ancestors(path: str) -> list[str]:
    out, p = [], Path(path)
    while p != p.parent:
        p = p.parent
        out.append(str(p))
    return out


def _real(path: str) -> str:
    return os.path.realpath(os.path.expanduser(path))


def program_root(program: str) -> str | None:
    """The folder an interpreter is installed in, if the sandbox can't read it already."""
    real = Path(_real(program))
    if any(str(real).startswith(p.rstrip("/") + "/") for p in SYSTEM_READ):
        return None                              # /bin/sh, /usr/bin/perl, Homebrew's node ...
    return str(real.parent.parent if real.parent.name == "bin" else real.parent)


def too_wide(path: str) -> bool:
    """A folder the sandbox must never be given whole: /, your home folder, or one above it."""
    real = _real(path)
    home = _real(str(Path.home()))
    return real == "/" or real == home or home.startswith(real.rstrip("/") + "/")


def profile(workspace: str, read: list[str] = (), write: list[str] = (), network: bool = False,
            proxy_port: int = 0) -> str:
    """A deny-by-default Seatbelt profile. `read`/`write`: extra folders (real paths). `proxy_port`:
    no network but QwO's proxy on 127.0.0.1 (a network scope)."""
    workspace = _real(workspace)
    read = [_real(p) for p in read if p]
    write = [_real(p) for p in write if p]
    for p in read + write + [workspace]:
        if too_wide(p):
            raise ValueError(f"refusing to give the sandbox all of {p}")
    readable = [p for p in SYSTEM_READ if os.path.exists(p)] + read + write + [workspace]
    literals = set(SYSTEM_LITERALS)
    for p in readable:
        literals.update(_ancestors(p))   # to look a path up, its parents' entries must be readable
    lines = [
        "(version 1)",
        "(deny default)",
        "(allow process-exec process-fork)",
        "(allow signal (target same-sandbox))",
        "(allow process-info* (target same-sandbox))",
        "(allow sysctl-read)",
        "(allow pseudo-tty)",
        "(allow ipc-posix-sem)",
        "(allow ipc-posix-shm-read-data ipc-posix-shm-read-metadata (ipc-posix-name \"apple.shm.notification_center\"))",
        "(allow mach-lookup (global-name \"com.apple.system.opendirectoryd.libinfo\")"
        " (global-name \"com.apple.system.logger\") (global-name \"com.apple.system.notification_center\")"
        " (global-name \"com.apple.logd\") (global-name \"com.apple.diagnosticd\"))",
        "(allow file-read-metadata " + " ".join(f"(literal {_q(p)})" for p in sorted(literals)) + ")",
        "(allow file-read* (literal \"/\") " + " ".join(f"(subpath {_q(p)})" for p in readable) + ")",
        "(allow file-write* " + " ".join(f"(subpath {_q(p)})" for p in write + [workspace]) +
        " (literal \"/dev/null\") (literal \"/dev/zero\") (literal \"/dev/tty\") (literal \"/dev/dtracehelper\"))",
        "(allow file-ioctl (literal \"/dev/null\") (literal \"/dev/tty\") (literal \"/dev/dtracehelper\"))",
        # never, whatever else allows it
        "(deny file-read* file-write* (subpath \"/Library/Keychains\") (subpath \"/private/var/db/sudo\"))",
    ]
    if network:
        lines += [
            "(allow network*)",
            "(allow mach-lookup (global-name \"com.apple.dnssd.service\") (global-name \"com.apple.mDNSResponder\")"
            " (global-name \"com.apple.trustd\") (global-name \"com.apple.trustd.agent\")"
            " (global-name \"com.apple.SystemConfiguration.configd\") (global-name \"com.apple.networkd\"))",
            "(allow file-read* (subpath \"/private/var/run\") (literal \"/private/var/run/resolv.conf\"))",
        ]
    elif proxy_port:
        lines += [
            f"(allow network-outbound (remote tcp \"localhost:{int(proxy_port)}\"))",
            "(allow mach-lookup (global-name \"com.apple.trustd\") (global-name \"com.apple.trustd.agent\"))",
        ]
    return "\n".join(lines) + "\n"


# ---- one run ----------------------------------------------------------------

@dataclass
class RunResult:
    exit_code: int | None = None
    stdout: str = ""
    stderr: str = ""
    seconds: float = 0.0
    stopped: str = ""                    # why it was stopped early ("time limit", "memory limit", ...)
    changed: list[tuple[str, int]] = field(default_factory=list)   # files new or changed, with sizes
    sandbox: str = ""
    error: str = ""                      # it could not be run at all
    note: str = ""                       # why this sandbox and not another ("Docker is not running")
    network: str = ""                    # with a network scope: where it went ("reached pypi.org (2)")


def _snapshot(root: Path) -> dict[str, tuple[int, int]]:
    out = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d != ".tmp"]
        for name in filenames:
            p = Path(dirpath) / name
            try:
                st = p.lstat()
            except OSError:
                continue
            out[str(p.relative_to(root))] = (st.st_size, st.st_mtime_ns)
            if len(out) > 5000:
                return out
    return out


def _user_processes() -> int:
    try:
        out = subprocess.run(["/bin/ps", "-U", str(os.getuid()), "-o", "pid="], capture_output=True, text=True, timeout=5)
        return len(out.stdout.split())
    except (OSError, subprocess.SubprocessError):
        return 500


def _processes() -> list[tuple[int, int, int, int]]:
    """(pid, parent pid, process group, memory in KB) of every process."""
    try:
        out = subprocess.run(["/bin/ps", "-A", "-o", "pid=,ppid=,pgid=,rss="], capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.SubprocessError):
        return []
    rows = []
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) == 4 and all(p.isdigit() for p in parts):
            rows.append(tuple(int(p) for p in parts))
    return rows


def _track(root: int, known: set[int]) -> tuple[list[tuple[int, int, int, int]], float]:
    """Add the run's processes to `known` (its group, and everything they started, even
    a process that left the group), and return the processes now and their memory in MB."""
    rows = _processes()
    grew = True
    while grew:
        grew = False
        for pid, ppid, pgid, _ in rows:
            if pid not in known and (pgid == root or ppid in known):
                known.add(pid)
                grew = True
    mine = [r for r in rows if r[0] in known]
    return mine, sum(r[3] for r in mine) / 1024


RUN_MARK = "AI_CONSOLE_SANDBOX_RUN"


def _marked(run_id: str) -> set[int]:
    """Processes whose environment carries this run's mark."""
    try:
        out = subprocess.run(["/bin/ps", "-E", "-A", "-o", "pid=,command="], capture_output=True, text=True,
                             timeout=5, errors="replace")
    except (OSError, subprocess.SubprocessError):
        return set()
    mark = f"{RUN_MARK}={run_id}"
    return {int(line.split()[0]) for line in out.stdout.splitlines()
            if mark in line and line.split() and line.split()[0].isdigit()}


def _reader(stream, sink: list[str], limit: int):
    kept = 0
    while True:
        chunk = stream.read(8192)
        if not chunk:
            break
        if kept < limit:               # past the limit it is still read, so the program never blocks
            text = chunk.decode("utf-8", errors="replace")
            sink.append(text[: limit - kept])
            kept += len(text)


def run(language: str, code: str, workspace: str, *, files: dict[str, str] | None = None, stdin: str = "",
        timeout: float = DEFAULT_TIMEOUT, network: bool = False, folder: str = "",
        memory_mb: int = MAX_MEMORY_MB, backend: str = "seatbelt", root: bool = False,
        powers=(), box: str = "", system: "System | None" = None, arch: str = "arm64",
        hosts=(), network_log: str = "") -> RunResult:
    """As _run_once (below), and `hosts`: a network scope (netscope.py) instead of all of the network
    or none: the run gets only QwO's proxy, which lets it reach those hosts and nothing else.
    `network_log`: a file every connection is added to (the chat's)."""
    scope, why = scope_for(network, hosts)
    if why:
        return RunResult(sandbox=kind(backend, language_name(language), system, arch), error=why)
    if scope is None:
        return _run_once(language, code, workspace, files=files, stdin=stdin, timeout=timeout, network=network,
                         folder=folder, memory_mb=memory_mb, backend=backend, root=root, powers=powers, box=box,
                         system=system, arch=arch)
    use, why = choose(backend, language_name(language))
    if use and not BACKENDS[use].scoped:
        return RunResult(sandbox=kind(backend, language_name(language), system, arch),
                         error=f"a network scope isn't available in {BACKENDS[use].title} yet: ask for no network, "
                               f"or for the network everywhere")
    with scoped_proxy(scope, unix=bool(use) and BACKENDS[use].executes, network_log=network_log) as held:
        res = _run_once(language, code, workspace, files=files, stdin=stdin, timeout=timeout, network=False,
                        folder=folder, memory_mb=memory_mb, backend=backend, root=root, powers=powers, box=box,
                        system=system, arch=arch, proxy=held.proxy)
    res.network = held.summary or "it reached nothing"
    return res


def scope_for(network: bool, hosts) -> tuple["netscope.Scope | None", str]:
    """The scope a run asks for: (None when it has all of the network or none, why it can't be read)."""
    if network or not hosts:
        return None, ""
    try:
        scope = netscope.Scope.parse(list(hosts))
    except ValueError as e:
        return None, f"network scope: {e}"
    if scope.everywhere:
        return None, "network scope: * is the network everywhere: ask for network=true instead"
    return (scope if scope.entries else None), ""


class _Scoped:
    def __init__(self, proxy: "netscope.Proxy", ledger: Path):
        self.proxy, self.ledger, self.summary = proxy, ledger, ""


@contextlib.contextmanager
def scoped_proxy(scope: "netscope.Scope", *, unix: bool, network_log: str = ""):
    """QwO's proxy for one run: on a Unix socket (relayed into a Linux box) or on 127.0.0.1 (for
    Seatbelt). Yields it (.proxy, .ledger); on the way out, stops it, sums up where the run went
    (.summary), adds its ledger to `network_log`, and removes its folder."""
    where = tempfile.mkdtemp(prefix="qwo-net-")
    ledger = Path(where) / "ledger.jsonl"
    held = _Scoped(netscope.start(scope, ledger, unix_path=str(Path(where) / "proxy.sock") if unix else "",
                                  tcp=not unix), ledger)
    try:
        yield held
    finally:
        held.proxy.stop()
        held.summary = netscope.summary(ledger)
        text = ""
        with contextlib.suppress(OSError):
            text = ledger.read_text(encoding="utf-8")
        if network_log and text:
            with contextlib.suppress(OSError):
                Path(network_log).parent.mkdir(parents=True, exist_ok=True)
                with open(network_log, "a", encoding="utf-8") as f:
                    f.write(text)
        shutil.rmtree(where, ignore_errors=True)


def _run_once(language: str, code: str, workspace: str, *, files: dict[str, str] | None = None, stdin: str = "",
              timeout: float = DEFAULT_TIMEOUT, network: bool = False, folder: str = "",
              memory_mb: int = MAX_MEMORY_MB, backend: str = "seatbelt", root: bool = False,
              powers=(), box: str = "", system: "System | None" = None, arch: str = "arm64",
              proxy: "netscope.Proxy | None" = None) -> RunResult:
    """Run `code` in `language` inside a sandbox (see the top), in `workspace` (made if missing).
    `root` and `powers` (POWERS) only in an Apple container or Docker. `box`: the chat's box,
    used once something was installed in it (install()). `system`: in that system's image, not
    the language's own (only in an Apple container or Docker)."""
    lang = language_name(language)
    arch = INTEL if system is not None and system.arch == INTEL else arch
    use, why = choose(backend, lang)
    res = RunResult(sandbox=kind(backend, lang, system, arch), note=why)
    if not use:
        res.error = why
        return res
    if refused := system_refused(use, system) or arch_refused(use, arch):
        res.error = refused
        return res
    powers, unknown = power_names(powers)
    if unknown:
        res.error = f"unknown powers {', '.join(unknown)}: the ones there are: {', '.join(POWERS)}"
        return res
    if refused := privileges_refused(use, root, powers):
        res.error = refused
        return res
    if use == "seatbelt" and not available():
        res.error = "no sandbox is available on this computer (it needs macOS's sandbox-exec)"
        return res
    b = BACKENDS[use]
    program = image_for(lang, system)[1] if b.linux else program_for(lang) if not b.executes else program_for(lang) or lang
    if program is None:
        known = ", ".join(languages())
        res.error = f"can't run {language!r} here: the languages this Mac has are {known}"
        return res
    ws = Path(workspace).expanduser()
    ws.mkdir(parents=True, exist_ok=True)
    ws = Path(_real(str(ws)))
    (ws / ".tmp").mkdir(exist_ok=True)
    for name, text in (files or {}).items():
        target = (ws / name).resolve()
        if target != ws and ws not in target.parents:
            res.error = f"file {name!r} would be outside the workspace"
            return res
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")
    script = ws / LANGUAGES[lang][0]
    script.write_text(code, encoding="utf-8")

    writable = []
    if folder:
        f = _real(folder)
        if not os.path.isdir(f):
            res.error = f"folder {folder!r} does not exist"
            return res
        if too_wide(f):
            res.error = f"{folder} is too wide to hand to the sandbox: choose a folder inside it"
            return res
        writable.append(f)
    if b.executes:
        as_root, caps = run_as(use, root, powers)
        image, program = image_for(lang, system) if b.linux else ("", program)
        in_box = bool(box) and b.in_box(box, image, arch)
        with b.run_lock(box if in_box else "", image, arch):
            extra = {"proxy": proxy} if proxy is not None else {}
            res = b.execute(res, image, program, script, ws, writable, stdin=stdin, network=network,
                            memory_mb=memory_mb, timeout=max(1.0, min(float(timeout or DEFAULT_TIMEOUT), MAX_TIMEOUT)),
                            as_root=as_root, caps=caps, box=box if in_box else "", env=system_env(system), arch=arch,
                            language=lang, **extra)
        if system is not None and "failed to find target executable" in res.error:
            # (the helper says so before the program starts; Docker gives exit code 127)
            res.error = (f"{program} is not in {system.name} yet: ask for it with install_tools (manager "
                         f"{system.manager}, the package that has {program}; a system starts small)")
        elif system is not None and res.exit_code == 127 and not res.error and not res.stopped:
            res.note = (res.note + "; " if res.note else "") + \
                ("exit code 127 is \"not found\": if a command it ran isn't in " if program in ("sh", "bash")
                 else f"exit code 127 is \"not found\": if {program} or a command it ran isn't in ") + \
                f"{system.name}, ask for it with install_tools (manager {system.manager})"
        return res
    try:
        prof = profile(str(ws), read=[program_root(program)], write=writable, network=network,
                       proxy_port=proxy.port if proxy is not None else 0)
    except ValueError as e:
        res.error = str(e)
        return res
    timeout = max(1.0, min(float(timeout or DEFAULT_TIMEOUT), MAX_TIMEOUT))
    run_id = uuid.uuid4().hex
    env = {
        "PATH": os.pathsep.join([str(Path(program).parent)] + SEARCH_PATH + ["/usr/sbin", "/sbin"]),
        "HOME": str(ws), "TMPDIR": str(ws / ".tmp"), "LANG": "en_US.UTF-8", "LC_ALL": "en_US.UTF-8",
        "PYTHONDONTWRITEBYTECODE": "1", "PYTHONUNBUFFERED": "1", "TERM": "dumb",
        RUN_MARK: run_id,                        # finds what it started, even outside its process group
    }
    if proxy is not None:
        env.update(netscope.env(proxy.url()))
    nproc = _user_processes() + MAX_PROCESSES
    cpu = int(timeout) + 5

    def limits():
        os.setsid()
        for what, value in ((resource.RLIMIT_CPU, cpu), (resource.RLIMIT_FSIZE, MAX_FILE_MB << 20),
                            (resource.RLIMIT_CORE, 0), (resource.RLIMIT_NPROC, nproc)):
            try:
                soft, hard = resource.getrlimit(what)
                value = value if hard == resource.RLIM_INFINITY else min(value, hard)
                resource.setrlimit(what, (value, hard))
            except (ValueError, OSError):
                pass

    before = _snapshot(ws)
    start = time.monotonic()
    try:
        proc = subprocess.Popen([SANDBOX_EXEC, "-p", prof, program, str(script)], cwd=ws, env=env,
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                preexec_fn=limits)
    except OSError as e:
        res.error = f"could not start: {e}"
        return res
    out: list[str] = []
    err: list[str] = []
    readers = [threading.Thread(target=_reader, args=(proc.stdout, out, MAX_OUTPUT), daemon=True),
               threading.Thread(target=_reader, args=(proc.stderr, err, MAX_OUTPUT), daemon=True)]
    for t in readers:
        t.start()
    try:
        if stdin:
            proc.stdin.write(stdin.encode("utf-8"))
        proc.stdin.close()
    except OSError:
        pass
    pgid = proc.pid                              # it leads a process group of its own (setsid)
    known = {proc.pid}
    next_check = 0.0
    while proc.poll() is None:
        now = time.monotonic()
        if now - start > timeout:
            res.stopped = f"time limit ({timeout:g} s)"
            break
        if now >= next_check:
            next_check = now + 0.25
            if _track(pgid, known)[1] > memory_mb:
                res.stopped = f"memory limit ({memory_mb} MB)"
                break
        time.sleep(0.05)
    # Stop everything it started, the processes that left its group included.
    try:
        os.killpg(pgid, signal.SIGKILL)
    except OSError:
        pass
    stray = {pid for pid, *_ in _track(pgid, known)[0]} | _marked(run_id)
    for pid in stray:
        if pid != os.getpid():
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
    proc.wait()
    for t in readers:
        t.join(timeout=2)
    res.seconds = time.monotonic() - start
    res.exit_code = proc.returncode
    if res.exit_code == -signal.SIGXCPU and not res.stopped:
        res.stopped = "CPU time limit"
    if res.exit_code == -signal.SIGXFSZ and not res.stopped:
        res.stopped = f"file size limit ({MAX_FILE_MB} MB)"
    res.stdout = "".join(out)
    res.stderr = "".join(err)
    for name, (size, mtime) in sorted(_snapshot(ws).items()):
        if name != script.name and before.get(name) != (size, mtime):
            res.changed.append((name, size))
    return res


def _docker(*args: str, timeout: float = 30) -> subprocess.CompletedProcess:
    return subprocess.run([docker_cli() or "docker", *args], capture_output=True, text=True, timeout=timeout)


# Where the chat's workspace is inside a container or VM: a path of its own, so
# nothing in there names this Mac's folders (your user name, the app's data
# folder). A folder you allow for a run keeps its own path, so the code can
# name it as you do.
GUEST_WS = "/workspace"


def _in_guest(path: Path, ws: Path) -> str:
    """`path`, inside the workspace, as the container or VM sees it."""
    return str(Path(GUEST_WS) / path.relative_to(ws))


def _docker_has(image: str) -> bool:
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        return _docker("image", "inspect", image).returncode == 0
    return False


def _run_docker(res: RunResult, image: str, program: str, script: Path, ws: Path, writable: list[str], *, stdin: str,
                network: bool, memory_mb: int, timeout: float, as_root: bool = False,
                caps: list[str] = (), box: str = "", keep: bool = False, argv=None, env=()) -> RunResult:
    """`box`: run in the chat's box (its image, if it has one); with `keep`, what the run changes
    is kept in it (`docker commit`: an install). `argv`: run that instead of the program."""
    cli = docker_cli() or "docker"
    try:
        if _docker("image", "inspect", image).returncode != 0:
            pulled = _docker("pull", image, timeout=900)
            if pulled.returncode != 0:
                res.error = f"Docker could not get the image {image}: " + \
                    (pulled.stderr.strip().splitlines() or ["no reason given"])[-1]
                return res
            res.note = (res.note + "; " if res.note else "") + f"fetched {image} first"
    except (OSError, subprocess.SubprocessError) as e:
        res.error = f"Docker did not answer ({type(e).__name__})"
        return res
    name = "aiconsole-run-" + uuid.uuid4().hex[:12]
    tag = docker_box_tag(box, image) if box else ""
    if tag and _docker_has(tag):
        res.note = (res.note + "; " if res.note else "") + "in this chat's box"
        start_from = tag
    else:
        start_from = image
    mounts = ["-v", f"{ws}:{GUEST_WS}"]
    for f in writable:
        mounts += ["-v", f"{f}:{f}"]                   # at the same path, so the code can name it as the user does
    cmd = [cli, "run", "--name", name, "-i",
           "--network", "bridge" if network else "none",
           *([] if keep else ["--read-only"]), "--tmpfs", "/tmp:rw,size=256m",
           "--user", "0:0" if as_root else f"{os.getuid()}:{os.getgid()}",
           "--cap-drop", "ALL", *[a for c in caps for a in ("--cap-add", c)],
           "--security-opt", "no-new-privileges",
           "--pids-limit", str(MAX_PROCESSES), "--memory", f"{memory_mb}m", "--memory-swap", f"{memory_mb}m",
           "--cpus", "2", "--ulimit", f"fsize={MAX_FILE_MB << 20}",
           *mounts, "-w", GUEST_WS,
           "-e", f"HOME={GUEST_WS}", "-e", "TMPDIR=/tmp", "-e", "LANG=C.UTF-8", "-e", "PYTHONUNBUFFERED=1",
           "-e", "PYTHONDONTWRITEBYTECODE=1", "-e", "TERM=dumb", *[a for e in env for a in ("-e", e)],
           # (stopped from inside too, should this server go away before it)
           start_from, "timeout", "-s", "KILL", str(int(timeout) + 5),
           *(argv or [program, _in_guest(script, ws)])]
    before = _snapshot(ws)
    start = time.monotonic()
    try:
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    except OSError as e:
        res.error = f"could not start Docker: {e}"
        return res
    out: list[str] = []
    err: list[str] = []
    readers = [threading.Thread(target=_reader, args=(proc.stdout, out, MAX_OUTPUT), daemon=True),
               threading.Thread(target=_reader, args=(proc.stderr, err, MAX_OUTPUT), daemon=True)]
    for t in readers:
        t.start()
    try:
        if stdin:
            proc.stdin.write(stdin.encode("utf-8"))
        proc.stdin.close()
    except OSError:
        pass
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        res.stopped = f"time limit ({timeout:g} s)"
        with contextlib.suppress(OSError, subprocess.SubprocessError):
            _docker("kill", name, timeout=20)
        with contextlib.suppress(subprocess.TimeoutExpired):
            proc.wait(timeout=20)
    for t in readers:
        t.join(timeout=2)
    res.seconds = time.monotonic() - start
    res.exit_code = proc.returncode
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        state = _docker("inspect", "-f", "{{.State.OOMKilled}} {{.State.ExitCode}}", name).stdout.split()
        if state and state[0] == "true" and not res.stopped:
            res.stopped = f"memory limit ({memory_mb} MB)"
        if len(state) > 1 and state[1].lstrip("-").isdigit():
            res.exit_code = int(state[1])
    if keep and res.exit_code == 0 and not res.stopped:
        # An install that worked: the container, as it is now, becomes the chat's box.
        try:
            committed = _docker("commit", name, tag, timeout=300)
            if committed.returncode != 0:
                res.error = "Docker could not keep the install: " + \
                    (committed.stderr.strip().splitlines() or ["no reason given"])[-1][:300]
            else:
                _remember_docker_box(box, tag)
        except (OSError, subprocess.SubprocessError) as e:
            res.error = f"Docker could not keep the install ({type(e).__name__})"
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        _docker("rm", "-f", name, timeout=30)
    # Docker's own failures (not the program's) say "docker:" on stderr with exit code 125.
    if res.exit_code == 125 and "".join(err).lstrip().startswith("docker:"):
        res.error = "Docker refused to run it: " + "".join(err).strip().splitlines()[0][:300]
        return res
    res.stdout = "".join(out)
    res.stderr = "".join(err)
    for name_, (size, mtime) in sorted(_snapshot(ws).items()):
        if name_ != script.name and before.get(name_) != (size, mtime):
            res.changed.append((name_, size))
    return res


def _remember_docker_box(box: str, tag: str) -> None:
    """The Docker images a box has, for Reset box to remove (docker_images.json in it)."""
    f = Path(box) / "docker_images.json"
    try:
        tags = json.loads(f.read_text()) if f.exists() else []
    except (OSError, ValueError):
        tags = []
    if tag not in tags:
        Path(box).mkdir(parents=True, exist_ok=True)
        f.write_text(json.dumps(tags + [tag]))


NETFWD_DIR = Path(__file__).resolve().parent / "netfwd"   # netfwd, built for Linux (vm/netfwd)
GUEST_PROXY_PORT = 3128
GUEST_PROXY_SOCKET = "/run/qwo-proxy.sock"
GUEST_NETFWD_DIR = "/run/qwo-netfwd"


def guest_proxy_args(proxy: "netscope.Proxy") -> list[str]:
    """The helper's arguments for a box held to a scope: the proxy's socket and netfwd shared in,
    and the variables that send programs to the proxy."""
    url = f"http://127.0.0.1:{GUEST_PROXY_PORT}"
    return (["--socket", f"{proxy.unix_path}:{GUEST_PROXY_SOCKET}",
             "--ro-share", f"{NETFWD_DIR}:{GUEST_NETFWD_DIR}"] +
            [a for k, v in netscope.env(url).items() for a in ("--env", f"{k}={v}")])


def guest_forwarder() -> list[str]:
    """What runs first in the box: netfwd, then the program (the VM's kernel is always arm64; it
    runs an Intel box's programs through Rosetta, and netfwd natively)."""
    return [f"{GUEST_NETFWD_DIR}/netfwd-linux-arm64", str(GUEST_PROXY_PORT), GUEST_PROXY_SOCKET, "--"]


def _run_apple(res: RunResult, image: str, program: str, script: Path, ws: Path, writable: list[str], *, stdin: str,
               network: bool, memory_mb: int, timeout: float, as_root: bool = False,
               caps: list[str] = (), box: str = "", keep: bool = False, argv=None, arch: str = "arm64",
               env=(), proxy: "netscope.Proxy | None" = None) -> RunResult:
    """`box`: run in the chat's box (its layer); with `keep`, the layer is made if it is not there
    yet (an install). `argv`: run that instead of the program. `proxy`: a network scope: no
    network, but the proxy's socket relayed in and netfwd serving it at 127.0.0.1:3128."""
    k = vm_kernel()
    status = Path(VM_DIR) / "runs" / f"{uuid.uuid4().hex}.json"
    status.parent.mkdir(parents=True, exist_ok=True)
    cmd = [VM_HELPER, "run", "--root", str(Path(VM_DIR) / "store"), "--kernel", str(Path(VM_DIR) / k["file"]),
           "--init", k["init_image"], "--image", image_ref(image),
           "--workdir", GUEST_WS, "--workspace", str(ws),
           "--uid", "0" if as_root else str(os.getuid()), "--gid", "0" if as_root else str(os.getgid()),
           *[a for c in caps for a in ("--cap", c)],
           "--memory", str(memory_mb), "--cpus", "2",
           *(["--platform", "linux/amd64"] if arch == INTEL else []),
           "--timeout", f"{timeout:g}", "--status", str(status),
           "--env", f"HOME={GUEST_WS}", "--env", "TMPDIR=/tmp", "--env", "LANG=C.UTF-8", "--env", "PYTHONUNBUFFERED=1",
           "--env", "PYTHONDONTWRITEBYTECODE=1", "--env", "TERM=dumb", *[a for e in env for a in ("--env", e)]]
    for f in writable:
        cmd += ["--share", f]                          # at its own path, so the code names it as the user does
    if network:
        cmd += ["--network"]
    fwd = []
    if proxy is not None:
        cmd += guest_proxy_args(proxy)
        fwd = guest_forwarder()
    if box and (keep or box_layer(box, image, arch).exists()):
        cmd += ["--layer", str(box_layer(box, image, arch))]
        if not keep:
            res.note = (res.note + "; " if res.note else "") + "in this chat's box"
    cmd += ["--", *fwd, *(argv or [program, _in_guest(script, ws)])]
    before = _snapshot(ws)
    start = time.monotonic()
    try:
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    except OSError as e:
        res.error = f"could not start the Apple container helper: {e}"
        return res
    out: list[str] = []
    err: list[str] = []
    readers = [threading.Thread(target=_reader, args=(proc.stdout, out, MAX_OUTPUT), daemon=True),
               threading.Thread(target=_reader, args=(proc.stderr, err, MAX_OUTPUT), daemon=True)]
    for t in readers:
        t.start()
    try:
        if stdin:
            proc.stdin.write(stdin.encode("utf-8"))
        proc.stdin.close()
    except OSError:
        pass
    try:
        # The helper stops the program at `timeout` itself; this is for an image's first download.
        proc.wait(timeout=timeout + 900)
    except subprocess.TimeoutExpired:
        proc.kill()                                    # the VM lives in the helper's process: it goes too
        proc.wait()
        res.stopped = f"time limit ({timeout:g} s)"
    for t in readers:
        t.join(timeout=2)
    res.seconds = time.monotonic() - start
    res.exit_code = proc.returncode
    try:
        done = json.loads(status.read_text())
        status.unlink()
    except (OSError, ValueError):
        done = {}
    # The helper's own lines on stderr are not the program's.
    lines = "".join(err).splitlines(keepends=True)
    mine = [ln for ln in lines if ln.startswith("aiconsole-vm:")]
    if any("fetching" in ln for ln in mine):
        res.note = (res.note + "; " if res.note else "") + f"fetched {image}{' (Intel)' if arch == INTEL else ''} first"
    if done.get("error"):
        res.error = "the Apple container could not run it: " + str(done["error"])[:300]
        return res
    if proc.returncode == 125 and not done:
        res.error = "the Apple container helper failed: " + (mine[-1].strip() if mine else "no reason given")[:300]
        return res
    if done.get("timed_out") and not res.stopped:
        res.stopped = f"time limit ({timeout:g} s)"
    elif done.get("exit_code") == 137 and not res.stopped:
        res.stopped = f"memory limit ({memory_mb} MB)"   # (the VM's OOM killer)
    if "exit_code" in done:
        res.exit_code = int(done["exit_code"])
        res.seconds = float(done.get("seconds", res.seconds))
    res.stdout = "".join(out)
    res.stderr = "".join(ln for ln in lines if not ln.startswith("aiconsole-vm:"))
    for name_, (size, mtime) in sorted(_snapshot(ws).items()):
        if name_ != script.name and before.get(name_) != (size, mtime):
            res.changed.append((name_, size))
    return res


def network_line(network: bool, hosts=()) -> dict:
    """The card's Network line: none, only these hosts, or everywhere (⚠)."""
    if hosts and not network:
        return {"label": "Network", "warn": False,
                "value": f"only {', '.join(hosts)}, through QwO's proxy: anything else is refused, and every "
                         "connection is logged"}
    return {"label": "Network", "warn": network,
            "value": "the internet and your local network (it could send data anywhere)" if network else "none"}


def describe(network: bool, folder: str, root: bool = False, powers=(), docker: bool = False, hosts=()) -> str:
    """What the run may do, in a few words."""
    parts = [f"network only to {', '.join(hosts)}" if hosts and not network
             else "network allowed for this run" if network else "no network"]
    powers, _ = power_names(powers)
    if root:
        parts.append("as root")
    elif powers:
        parts.append(("as root with only " if docker else "as you with ") + ", ".join(powers))
    parts.append(f"may change {folder}" if folder else "writes only to its workspace")
    return ", ".join(parts)


def report(res: RunResult, *, network: bool = False, folder: str = "", note: str = "", root: bool = False,
           powers=(), hosts=()) -> str:
    """The run, as text for the model (and the chat)."""
    head = (f"sandbox: {res.sandbox} "
            f"({describe(network, folder, root, powers, res.sandbox.startswith('Docker'), hosts)})")
    if note:
        head += f" · {note}"
    if res.note:
        head += f" · {res.note}"
    if res.error:
        return f"{head}\nNOT RUN: {res.error}"
    lines = [head]
    status = f"exit code {res.exit_code}" if not res.stopped else f"stopped: {res.stopped}"
    lines.append(f"{status} · {res.seconds:.2f} s")
    for label, text in (("stdout", res.stdout), ("stderr", res.stderr)):
        if text:
            cut = len(text) >= MAX_OUTPUT
            lines.append(f"--- {label}{' (cut short)' if cut else ''} ---")
            lines.append(text.rstrip("\n"))
    if not res.stdout and not res.stderr:
        lines.append("(no output)")
    if res.network:
        lines.append(f"network: {res.network}")
    if res.changed:
        shown = ", ".join(f"{n} ({s} bytes)" for n, s in res.changed[:40])
        more = f" and {len(res.changed) - 40} more" if len(res.changed) > 40 else ""
        lines.append(f"files written in the workspace: {shown}{more}")
    return "\n".join(lines)
