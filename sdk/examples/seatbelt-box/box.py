"""Running code under macOS's Seatbelt (`sandbox-exec`), denied everything by default.

What a run may do:

  - read the system (/usr, /System, ...) and its interpreter's own folder;
  - read and write its workspace (its HOME, with TMPDIR in it) and the folders it
    was given (`writable`); nothing else, and nothing in your home folder, whose
    names can't even be listed;
  - no network, unless the run asks for it (`network`);
  - a clean environment: only what a program needs, plus the run's own `env`;
  - a time limit, a CPU time limit, a file size limit and a memory limit; every
    process it starts runs in the same sandbox, and all of them are stopped when
    the run ends (those that left its process group too);
  - at most 40 000 characters of stdout and of stderr kept.
"""
from __future__ import annotations

import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path

from aiconsole_plugin import RunRequest, RunResult

SANDBOX_EXEC = "/usr/bin/sandbox-exec"
MAX_OUTPUT = 40_000
MAX_TIMEOUT = 600.0
MAX_FILE_MB = 200
MIN_MEMORY_MB, MAX_MEMORY_MB = 64, 16_384
SEARCH_PATH = ["/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"]

# What a program needs to read to start at all. Anything else (but its interpreter's folder
# and its workspace) is denied.
SYSTEM_READ = [
    "/usr", "/bin", "/sbin", "/System", "/Library/Apple", "/Library/Frameworks", "/Library/Python",
    "/Library/Developer/CommandLineTools", "/Applications/Xcode.app/Contents/Developer",
    "/private/etc", "/private/var/db/dyld", "/private/var/db/timezone", "/private/var/select",
    "/dev", "/opt/homebrew", "/usr/local",
]
SYSTEM_LITERALS = ["/", "/etc", "/var", "/tmp", "/private", "/private/var", "/private/var/db"]

LANGUAGES = {"python": "main.py", "bash": "main.sh", "sh": "main.sh"}
ALIASES = {"py": "python", "python3": "python", "shell": "sh"}
ENV_NAME = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
RUN_MARK = "AICONSOLE_SEATBELT_BOX_RUN"         # finds what a run started, even outside its group


def interpreter(language: str) -> str | None:
    """The program that runs `language` here (None if this Mac has none)."""
    if language == "python":
        return sys.executable or shutil.which("python3", path=os.pathsep.join(SEARCH_PATH))
    path = {"bash": "/bin/bash", "sh": "/bin/sh"}.get(language)
    return path if path and os.access(path, os.X_OK) else None


# ---- the profile ------------------------------------------------------------------------------

def _q(path: str) -> str:
    return '"' + path.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _real(path: str) -> str:
    return os.path.realpath(os.path.expanduser(path))


def _ancestors(path: str) -> list[str]:
    out, p = [], Path(path)
    while p != p.parent:
        p = p.parent
        out.append(str(p))
    return out


def too_wide(path: str) -> bool:
    """A folder never given whole: /, your home folder, or one above it."""
    real, home = _real(path), _real(str(Path.home()))
    return real == "/" or real == home or home.startswith(real.rstrip("/") + "/")


def program_root(program: str) -> str | None:
    """The folder an interpreter is installed in, if the system folders don't cover it."""
    real = Path(_real(program))
    if any(str(real).startswith(p.rstrip("/") + "/") for p in SYSTEM_READ):
        return None
    return str(real.parent.parent if real.parent.name == "bin" else real.parent)


def profile(workspace: str, read: list[str], write: list[str], network: bool) -> str:
    """A deny-by-default Seatbelt profile (all paths real)."""
    for p in [workspace, *read, *write]:
        if too_wide(p):
            raise ValueError(f"refusing to give the sandbox all of {p}")
    readable = [p for p in SYSTEM_READ if os.path.exists(p)] + read + write + [workspace]
    literals = set(SYSTEM_LITERALS)
    for p in readable:
        literals.update(_ancestors(p))       # to look a path up, its parents' entries must be readable
    writable = write + [workspace]
    lines = [
        "(version 1)",
        "(deny default)",
        "(allow process-exec process-fork)",
        "(allow signal (target same-sandbox))",
        "(allow process-info* (target same-sandbox))",
        "(allow sysctl-read)",
        "(allow pseudo-tty)",
        "(allow ipc-posix-sem)",
        "(allow mach-lookup (global-name \"com.apple.system.opendirectoryd.libinfo\")"
        " (global-name \"com.apple.system.logger\") (global-name \"com.apple.system.notification_center\")"
        " (global-name \"com.apple.logd\") (global-name \"com.apple.diagnosticd\"))",
        "(allow file-read-metadata " + " ".join(f"(literal {_q(p)})" for p in sorted(literals)) + ")",
        "(allow file-read* (literal \"/\") " + " ".join(f"(subpath {_q(p)})" for p in readable) + ")",
        "(allow file-write* " + " ".join(f"(subpath {_q(p)})" for p in writable) +
        " (literal \"/dev/null\") (literal \"/dev/zero\") (literal \"/dev/tty\") (literal \"/dev/dtracehelper\"))",
        "(allow file-ioctl (literal \"/dev/null\") (literal \"/dev/tty\") (literal \"/dev/dtracehelper\"))",
        "(deny file-read* file-write* (subpath \"/Library/Keychains\") (subpath \"/private/var/db/sudo\"))",
    ]
    if network:
        lines += [
            "(allow network*)",
            "(allow mach-lookup (global-name \"com.apple.dnssd.service\") (global-name \"com.apple.mDNSResponder\")"
            " (global-name \"com.apple.trustd\") (global-name \"com.apple.trustd.agent\")"
            " (global-name \"com.apple.SystemConfiguration.configd\") (global-name \"com.apple.networkd\"))",
            "(allow file-read* (subpath \"/private/var/run\"))",
        ]
    return "\n".join(lines) + "\n"


# ---- the processes of a run -------------------------------------------------------------------

def _processes() -> list[tuple[int, int, int, int]]:
    """(pid, parent pid, process group, memory in KB) of every process."""
    try:
        out = subprocess.run(["/bin/ps", "-A", "-o", "pid=,ppid=,pgid=,rss="], capture_output=True, text=True,
                             timeout=5)
    except (OSError, subprocess.SubprocessError):
        return []
    rows = []
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) == 4 and all(p.isdigit() for p in parts):
            rows.append((int(parts[0]), int(parts[1]), int(parts[2]), int(parts[3])))
    return rows


def _track(group: int, known: set[int]) -> float:
    """Add the run's processes to `known` (its group, and all they started, even a process that
    left the group); returns their memory in MB."""
    rows = _processes()
    grew = True
    while grew:
        grew = False
        for pid, ppid, pgid, _ in rows:
            if pid not in known and (pgid == group or ppid in known):
                known.add(pid)
                grew = True
    return sum(rss for pid, _, _, rss in rows if pid in known) / 1024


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


def _drain(stream, sink: list[str], limit: int) -> None:
    """Read a stream to its end, keeping its first `limit` characters (it is read to the end
    whatever, so the program never blocks on a full pipe)."""
    kept = 0
    while chunk := stream.read(8192):
        if kept < limit:
            text = chunk.decode("utf-8", errors="replace")
            sink.append(text[: limit - kept])
            kept += len(text)


# ---- a run ------------------------------------------------------------------------------------

def available() -> tuple[bool, str]:
    """(whether Seatbelt can be used here, why not)."""
    if sys.platform != "darwin":
        return False, "Seatbelt is macOS's: this isn't a Mac"
    if not os.access(SANDBOX_EXEC, os.X_OK):
        return False, f"{SANDBOX_EXEC} is missing"
    try:
        trial = subprocess.run([SANDBOX_EXEC, "-p", "(version 1)(allow default)", "/usr/bin/true"],
                               capture_output=True, timeout=10)
    except (OSError, subprocess.SubprocessError) as e:
        return False, f"sandbox-exec can't be run: {e}"
    if trial.returncode != 0:
        return False, ("sandbox-exec doesn't work here (is this already in a sandbox?): "
                       + trial.stderr.decode(errors="replace").strip()[:200])
    return True, ""


def run(req: RunRequest) -> RunResult:
    """Run one request (see the top)."""
    res = RunResult()
    language = ALIASES.get(req.language.strip().lower(), req.language.strip().lower())
    if req.as_root or req.caps:
        res.error = "root and powers need a backend that runs Linux: a Seatbelt box runs on your Mac as you"
        return res
    if not req.argv and language not in LANGUAGES:
        res.error = f"a Seatbelt box runs {', '.join(LANGUAGES)}, not {req.language!r}"
        return res
    if not req.workspace or not os.path.isdir(req.workspace):
        res.error = "the workspace folder isn't there"
        return res
    ws = _real(req.workspace)
    if too_wide(ws):
        res.error = f"{req.workspace} is too wide to be a workspace"
        return res

    if req.argv:
        program = req.argv[0] if os.path.isabs(req.argv[0]) else \
            shutil.which(req.argv[0], path=os.pathsep.join(SEARCH_PATH))
        if not program or not os.access(program, os.X_OK):
            res.error = f"there is no program {req.argv[0]!r} here"
            return res
        command = [program, *req.argv[1:]]
    else:
        program = interpreter(language)
        if program is None:
            res.error = f"this Mac has no {language}"
            return res
        script = Path(req.script or LANGUAGES[language])
        script = Path(_real(str(script if script.is_absolute() else Path(ws) / script)))
        if Path(ws) not in script.parents or not script.is_file():
            res.error = f"the script {req.script!r} isn't in the workspace"
            return res
        command = [program, str(script)]

    writable = []
    for folder in req.writable:
        real = _real(folder)
        if not os.path.isdir(real):
            res.error = f"the folder {folder!r} isn't there"
            return res
        if too_wide(real):
            res.error = f"{folder} is too wide to hand to the sandbox"
            return res
        writable.append(real)
    root = program_root(program)
    try:
        prof = profile(ws, [root] if root else [], writable, req.network)
    except ValueError as e:
        res.error = str(e)
        return res

    timeout = max(1.0, min(float(req.timeout or 60), MAX_TIMEOUT))
    memory_mb = max(MIN_MEMORY_MB, min(int(req.memory_mb or 2048), MAX_MEMORY_MB))
    run_id = uuid.uuid4().hex
    Path(ws, ".tmp").mkdir(exist_ok=True)
    env = {
        "PATH": os.pathsep.join([str(Path(program).parent)] + SEARCH_PATH),
        "HOME": ws, "TMPDIR": str(Path(ws, ".tmp")), "LANG": "en_US.UTF-8", "LC_ALL": "en_US.UTF-8",
        "PYTHONDONTWRITEBYTECODE": "1", "PYTHONUNBUFFERED": "1", "TERM": "dumb",
    }
    for entry in req.env:
        name, sep, value = entry.partition("=")
        if sep and ENV_NAME.match(name):
            env[name] = value
    env[RUN_MARK] = run_id
    # The limits are set by a shell that then becomes sandbox-exec (setting them in this
    # program, between fork and exec, isn't safe with its threads).
    limits = f"ulimit -t {int(timeout) + 5} && ulimit -f {MAX_FILE_MB * 2048} && ulimit -c 0 && exec \"$@\""
    argv = ["/bin/sh", "-c", limits, "sh", SANDBOX_EXEC, "-p", prof, *command]

    start = time.monotonic()
    try:
        proc = subprocess.Popen(argv, cwd=ws, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, start_new_session=True)
    except OSError as e:
        res.error = f"could not start: {e}"
        return res
    out: list[str] = []
    err: list[str] = []
    readers = [threading.Thread(target=_drain, args=(proc.stdout, out, MAX_OUTPUT), daemon=True),
               threading.Thread(target=_drain, args=(proc.stderr, err, MAX_OUTPUT), daemon=True)]
    for t in readers:
        t.start()
    try:
        if req.stdin:
            proc.stdin.write(req.stdin.encode("utf-8"))
        proc.stdin.close()
    except OSError:
        pass                                     # it ended, or doesn't read its input

    group, known, next_check = proc.pid, {proc.pid}, 0.0
    while proc.poll() is None:
        now = time.monotonic()
        if now - start > timeout:
            res.stopped = f"time limit ({timeout:g} s)"
            break
        if now >= next_check:
            next_check = now + 0.5
            if _track(group, known) > memory_mb:
                res.stopped = f"memory limit ({memory_mb} MB)"
                break
        time.sleep(0.05)
    # Stop everything it started: its group, what left the group, and what carries its mark.
    try:
        os.killpg(group, signal.SIGKILL)
    except OSError:
        pass
    _track(group, known)
    for pid in known | _marked(run_id):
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
    if not res.stopped and res.exit_code == -signal.SIGXCPU:
        res.stopped = "CPU time limit"
    if not res.stopped and res.exit_code == -signal.SIGXFSZ:
        res.stopped = f"file size limit ({MAX_FILE_MB} MB)"
    res.stdout, res.stderr = "".join(out), "".join(err)
    return res
