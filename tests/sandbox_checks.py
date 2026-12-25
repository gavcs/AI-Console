#!/usr/bin/env python3
"""Checks on the code runner: python/sandbox.py and python/mcp_sandbox.py.

    python3 sandbox_checks.py <project root> <temp dir>

The sandbox itself: code runs and its output comes back; it can't read
your home folder or a folder outside its workspace (with every interpreter,
/bin/sh included), can't reach the network unless the run allows it, can
write a folder only when the run is given it, gets none of the app's
environment, and is stopped by the time and memory limits, with whatever it
started (a process that left its group included).

The MCP server, driven over stdio as a client would: each run waits for an
answer in the approvals folder (allow, deny, withdrawn, "always for this
chat"), runs that want the network or a folder ask even when runs are
allowed for the chat, and the workspace tools need no approval. Prints one
"ok"/"FAILED" line per check; exit code 1 if any failed.
"""
import asyncio
import json
import os
import socket
import sys
import threading
import time
from pathlib import Path

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ROOT, TMP = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(ROOT / "python"))
import sandbox  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print(f"  {'ok' if ok else 'FAILED'}: {what}")
    failures += 0 if ok else 1


TMP.mkdir(parents=True, exist_ok=True)
WS = TMP / "workspace"
OUTSIDE = TMP / "outside"
OUTSIDE.mkdir(exist_ok=True)
(OUTSIDE / "secret.txt").write_text("not for the sandbox")


def listener():
    srv = socket.socket()
    srv.bind(("127.0.0.1", 0))
    srv.listen(5)
    threading.Thread(target=lambda: [srv.accept()[0].close() for _ in range(5)], daemon=True).start()
    return srv.getsockname()[1]


def sandbox_checks():
    if not sandbox.available():
        check(False, "sandbox-exec is available")
        return
    r = sandbox.run("python", "print(6*7)\nopen('made.txt','w').write('x')", str(WS))
    check(r.exit_code == 0 and r.stdout.strip() == "42", "python runs and its output comes back")
    check(("made.txt", 1) in r.changed, "files it writes are reported")
    r = sandbox.run("python", "import sys; sys.exit(3)", str(WS))
    check(r.exit_code == 3, "the exit code comes back")

    home = str(Path.home())
    for lang, code in [("python", f"import os\ntry:\n  os.listdir({home!r}); print('READ')\nexcept OSError: print('blocked')"),
                       ("sh", f"ls {home} >/dev/null 2>&1 && echo READ || echo blocked"),
                       ("bash", f"cat {OUTSIDE}/secret.txt >/dev/null 2>&1 && echo READ || echo blocked"),
                       ("sh", f"ls {OUTSIDE} >/dev/null 2>&1 && echo READ || echo blocked"),
                       ("perl", f"opendir(D, '{OUTSIDE}') ? print \"READ\\n\" : print \"blocked\\n\"")]:
        if sandbox.program_for(lang):
            r = sandbox.run(lang, code, str(WS))
            check(r.stdout.strip() == "blocked", f"{lang} can't read outside its workspace ({code[:40].replace(chr(10), ' ')}…)")
    if sandbox.program_for("javascript"):
        r = sandbox.run("javascript", f"try{{require('fs').readdirSync({home!r});console.log('READ')}}catch(e){{console.log('blocked')}}", str(WS))
        check(r.stdout.strip() == "blocked", "node can't read your home folder")

    port = listener()
    code = f"import socket\ntry:\n  socket.create_connection(('127.0.0.1',{port}),3); print('connected')\nexcept OSError: print('blocked')"
    check(sandbox.run("python", code, str(WS)).stdout.strip() == "blocked", "no network by default")
    check(sandbox.run("python", code, str(WS), network=True).stdout.strip() == "connected",
          "network when the run allows it")

    # 0.2.2: a network scope. Only QwO's proxy, which reaches the hosts in scope and refuses the rest.
    import http.server

    class Hello(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Length", "5")
            self.end_headers()
            self.wfile.write(b"hello")

        def log_message(self, *a):
            pass

    web = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Hello)
    threading.Thread(target=web.serve_forever, daemon=True).start()
    wport = web.server_address[1]
    code = (f"import urllib.request, socket\n"
            f"print(urllib.request.urlopen('http://127.0.0.1:{wport}/', timeout=10).read().decode())\n"
            f"try:\n  urllib.request.urlopen('https://example.com/', timeout=10); print('REACHED')\n"
            f"except Exception as e: print('refused' if '403' in str(e) else 'other: ' + str(e))\n"
            f"try:\n  socket.create_connection(('127.0.0.1',{port}),3); print('direct REACHED')\n"
            f"except OSError: print('direct blocked')")
    log = TMP / "network.jsonl"
    r = sandbox.run("python", code, str(WS), hosts=[f"127.0.0.1:{wport}"], network_log=str(log))
    check(r.stdout.split() == ["hello", "refused", "direct", "blocked"],
          "a run with a network scope reaches a host in scope through the proxy, and nothing else")
    check(r.network.startswith(f"reached 127.0.0.1:{wport} (1)") and "refused example.com (1)" in r.network and
          f"network: {r.network}" in sandbox.report(r, hosts=[f"127.0.0.1:{wport}"]) and
          len(log.read_text().splitlines()) == 2, "...and its report and the chat's log say where it went")
    r = sandbox.run("python", "print(1)", str(WS), hosts=["bad host!"])
    check("network scope" in r.error and "can't read" in r.error, "a scope it can't read is refused, saying why")
    web.shutdown()

    folder = TMP / "folder"
    folder.mkdir(exist_ok=True)
    code = f"open({str(folder / 'w.txt')!r},'w').write('hi'); print('wrote')"
    r = sandbox.run("python", code, str(WS))
    check(r.exit_code != 0 and not (folder / "w.txt").exists(), "can't write a folder it wasn't given")
    r = sandbox.run("python", code, str(WS), folder=str(folder))
    check(r.stdout.strip() == "wrote" and (folder / "w.txt").exists(), "writes the folder it was given")
    r = sandbox.run("sh", "echo x", str(WS), folder=home)
    check(bool(r.error) and r.exit_code is None, "refuses to be given your whole home folder")

    os.environ["AI_CONSOLE_TEST_SECRET"] = "value-not-for-the-sandbox-4242"
    r = sandbox.run("sh", "env", str(WS))
    check("value-not-for-the-sandbox-4242" not in r.stdout and f"HOME={os.path.realpath(WS)}" in r.stdout,
          "a clean environment: no keys of the app, HOME is the workspace")

    t = time.monotonic()
    r = sandbox.run("python", "import time\nprint('started', flush=True)\ntime.sleep(60)", str(WS), timeout=2)
    check(r.stopped.startswith("time limit") and r.stdout.strip() == "started" and time.monotonic() - t < 8,
          "the time limit stops it, and what it printed is kept")
    r = sandbox.run("python", "x=[]\nwhile True: x.append(bytearray(20_000_000))", str(WS), memory_mb=200, timeout=30)
    check(r.stopped.startswith("memory limit"), "the memory limit stops it")
    code = ("import os,time\nif os.fork()==0:\n  os.setsid()\n  if os.fork()==0:\n"
            "    open('child.pid','w').write(str(os.getpid())); time.sleep(60)\n  os._exit(0)\ntime.sleep(1)")
    t = time.monotonic()
    sandbox.run("python", code, str(WS), timeout=10)
    pid = int((WS / "child.pid").read_text())
    time.sleep(0.3)
    try:
        os.kill(pid, 0)
        alive = True
    except OSError:
        alive = False
    check(not alive and time.monotonic() - t < 6, "a process that left its group is stopped with the run")
    r = sandbox.run("cobol", "x", str(WS))
    check("can't run" in r.error, "an unknown language is refused")

    # The chat's shell: each command starts where the last one ended.
    sh_ws = TMP / "shell_ws"
    out = []
    for c in ("mkdir -p a/b && cd a/b && export TARGET=10.0.0.5 && plain=x",
              "echo in $(pwd) $TARGET ${plain:-unset}; cd ..; false",
              "pwd; env | grep -c AI_CONSOLE_SANDBOX_RUN"):
        out.append(sandbox.run("bash", sandbox.shell_script(c), str(sh_ws)))
    real = os.path.realpath(sh_ws)
    check(out[1].stdout.split() == ["in", f"{real}/a/b", "10.0.0.5", "unset"] and out[1].exit_code == 1
          and out[2].stdout.split()[0] == f"{real}/a" and sandbox.shell_cwd(str(sh_ws)) == "~/a",
          "the shell keeps its folder and exported variables between commands (not plain ones), and exit codes")
    check("AI_CONSOLE" not in (sh_ws / ".shell" / "env").read_text() and out[2].stdout.split()[1] == "1",
          "...but never the run's own marker (each run's is its own, so all it started is stopped)")
    r = sandbox.run("python", "print(1)", str(WS), root=True)
    check(r.exit_code is None and "need an Apple container or Docker" in r.error,
          "root is refused in Seatbelt (it runs on the Mac itself)")
    r = sandbox.run("python", "print(1)", str(WS), powers=["net_raw"])
    check(r.exit_code is None and "need an Apple container or Docker" in r.error, "...and so are powers")
    r = sandbox.run("python", "print(1)", str(WS), backend="seatbelt", powers=["sys_admin"])
    check("unknown powers sys_admin" in r.error, "a power not on the list is refused")


# ---- the MCP server -----------------------------------------------------------

APPROVALS = TMP / "approvals"
ALLOW = TMP / "allow.json"


class Approver:
    """Plays the app: answers each request with the next decision."""

    def __init__(self):
        self.answers: list[dict | None] = []     # None: take the request back
        self.seen: list[dict] = []
        self.stop = False
        threading.Thread(target=self.loop, daemon=True).start()

    def loop(self):
        while not self.stop:
            for req in sorted(APPROVALS.glob("*.json")) if APPROVALS.exists() else []:
                if req.name.endswith((".answer.json", ".result.json", ".tmp")):
                    continue
                if any(s.get("id") == req.stem for s in self.seen):
                    continue
                try:
                    data = json.loads(req.read_text())
                except (OSError, ValueError):
                    continue
                self.seen.append(data)
                a = self.answers.pop(0) if self.answers else {"decision": "deny"}
                if a is None:
                    req.unlink()
                else:
                    if a.get("mode"):              # what the app writes for that answer
                        ALLOW.write_text(json.dumps(a.pop("mode")))
                    elif a.get("always"):
                        ALLOW.write_text(json.dumps({"runs": True}))
                    (APPROVALS / f"{req.stem}.answer.json").write_text(json.dumps(a))
            time.sleep(0.05)


async def call(session, tool, **args):
    res = await session.call_tool(tool, args)
    return "\n".join(c.text for c in res.content if getattr(c, "text", None))


async def server_checks():
    params = StdioServerParameters(command=sys.executable,
                                   args=[str(ROOT / "python" / "mcp_sandbox.py"), "--workspace", str(TMP / "mcp_ws"),
                                         "--approvals", str(APPROVALS), "--sandbox", "seatbelt", "--allow-file", str(ALLOW),
                                         "--who", "Test worker", "--extras", "intel,cpus,windows"])
    ap = Approver()
    async with stdio_client(params) as (r, w), ClientSession(r, w) as s:
        await s.initialize()
        names = {t.name for t in (await s.list_tools()).tools}
        check({"run_code", "list_files", "read_file"} <= names, "the server has run_code, list_files and read_file")

        ap.answers = [{"decision": "allow"}]
        out = await call(s, "run_code", language="python", code="print('approved run')", purpose="say hi")
        req = ap.seen[-1] if ap.seen else {}
        check("approved run" in out and "allowed once" in out and "macOS Seatbelt" in out,
              "an allowed run runs, and says which sandbox ran it")
        check(req.get("purpose") == "say hi" and req.get("who") == "Test worker" and req.get("can_always") is True
              and "print('approved run')" in req.get("code", ""), "the request shows the code, purpose and who asked")
        result = APPROVALS / f"{req.get('id')}.result.json"
        check(result.exists() and "approved run" in json.loads(result.read_text())["report"],
              "an approved run's report is left for the chat's card, in case nobody waits for it")
        result.unlink()
        check(not any(APPROVALS.glob("*.json")), "request and answer files are removed afterwards")

        ap.answers = [{"decision": "deny", "note": "not now"}]
        out = await call(s, "run_code", language="python", code="open('denied.txt','w')")
        check("NOT RUN" in out and "not now" in out and not (TMP / "mcp_ws" / "denied.txt").exists(),
              "a denied run doesn't run, and the model is told why")

        ap.answers = [None]
        out = await call(s, "run_code", language="sh", code="echo x")
        check("withdrawn" in out, "a request the app takes back is not run")

        ap.answers = [{"decision": "allow", "always": True}]
        await call(s, "run_code", language="sh", code="echo first")
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo second")
        check("second" in out and len(ap.seen) == n and "allowed for this chat" in out,
              "after \"Always for this chat\" plain runs don't ask")

        ap.answers = [{"decision": "deny"}]
        out = await call(s, "run_code", language="sh", code="echo net", network=True)
        check(len(ap.seen) == n + 1 and ap.seen[-1].get("network") is True and ap.seen[-1].get("can_always") is True
              and "NOT RUN" in out, "a run that wants more (the network) than was granted asks even so")
        ap.answers = [{"decision": "deny"}]
        await call(s, "run_code", language="sh", code="echo f", folder=str(TMP / "folder"))
        check(len(ap.seen) == n + 2 and ap.seen[-1].get("folder"), "so does a run that wants a folder")

        out = await call(s, "run_code", language="sh", code="echo f", folder=str(Path.home()))
        check("too wide" in out and len(ap.seen) == n + 2, "your home folder is refused without asking")
        out = await call(s, "run_code", language="sh", code="echo r", root=True)
        check("NOT RUN" in out and "Apple container or Docker" in out and len(ap.seen) == n + 2,
              "root in Seatbelt is refused before asking you")

        req = ap.seen[-2]
        labels = [x["label"] for x in req.get("permissions", [])]
        net = next((x for x in req.get("permissions", []) if x["label"] == "Network"), {})
        check(labels == ["Sandbox", "Network", "Runs as", "Powers", "Your files", "Limits"] and net.get("warn")
              and req.get("always_asks") == "" and req.get("root") is False and req.get("powers") == [],
              "a request lists every permission the run asks for, the network marked")

        # "Like this": a run granted the network makes later network runs go ahead, not folders.
        ALLOW.write_text(json.dumps({"mode": "like", "granted": {"network": True, "root": False, "powers": []}}))
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo likenet", network=True)
        check(len(ap.seen) == n and "allowed for this chat" in out,
              "runs asking for no more than what was granted go ahead without asking")
        ap.answers = [{"decision": "deny"}]
        await call(s, "run_code", language="sh", code="echo f2", folder=str(TMP / "folder"))
        check(len(ap.seen) == n + 1 and ap.seen[-1].get("always_asks") == "it wants one of your folders"
              and ap.seen[-1].get("can_always") is False, "a folder still asks, and says why")
        # 0.2.2: a network scope asks, shows its hosts (no ⚠), and "like this" covers the same hosts.
        ALLOW.write_text(json.dumps({"mode": "like", "granted": {"network": False, "root": False, "powers": [],
                                                                  "hosts": ["127.0.0.0/8:9"]}}))
        n = len(ap.seen)
        ap.answers = [{"decision": "deny"}]
        out = await call(s, "run_code", language="sh", code="echo h", hosts=["example.com", "*.pythonhosted.org"])
        req = ap.seen[-1] if len(ap.seen) == n + 1 else {}
        net = next((x for x in req.get("permissions", []) if x["label"] == "Network"), {})
        check(req.get("hosts") == ["example.com", "*.pythonhosted.org"] and req.get("network") is False and
              not net.get("warn") and "only example.com, *.pythonhosted.org" in net.get("value", "") and "NOT RUN" in out,
              "a run with a network scope asks, and its card lists the hosts")
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo likehost", hosts=["127.0.0.1:9"])
        check(len(ap.seen) == n and "allowed for this chat" in out and "network only to 127.0.0.1:9" in out,
              "hosts within what was allowed for this chat go ahead without asking")
        out = await call(s, "run_code", language="sh", code="echo h", hosts=["bad host!"])
        check("NOT RUN" in out and "can't read" in out and len(ap.seen) == n, "a scope it can't read isn't asked about")
        ALLOW.write_text(json.dumps({"mode": "all"}))
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo allnet", network=True)
        check(len(ap.seen) == n and "Allow all is on" in out, "Allow all: a network run goes ahead without asking")
        out = await call(s, "screenshot")
        check("NO SCREEN" in out and "start_app" in out, "screenshot with no GUI program running says how to start one")
        # 0.2.2: danger mode :P: nothing asks, not even a run that wants one of your folders.
        ALLOW.write_text(json.dumps({"mode": "danger"}))
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo dangerous > w2.txt; echo done",
                         folder=str(TMP / "folder"))
        check(len(ap.seen) == n and "danger mode is on" in out and "done" in out,
              "danger mode: a run that wants one of your folders goes ahead without asking")
        ALLOW.unlink()
        n = len(ap.seen)
        ap.answers = [{"decision": "allow"}]
        out = await call(s, "run_shell", command="cd /tmp && echo shell-ok", purpose="a step")
        req = ap.seen[-1]
        starts = next((x for x in req.get("permissions", []) if x["label"] == "Starts in"), {})
        check("shell-ok" in out and req.get("kind") == "shell" and req.get("code") == "cd /tmp && echo shell-ok"
              and starts.get("value", "").startswith("~"),
              "run_shell asks with the command itself (not its wrapper) and where the shell starts")
        n = len(ap.seen)
        out = await call(s, "install_tools", manager="apt", packages=["nmap"], purpose="scan")
        check(out.startswith("NOT INSTALLED") and "Apple container or Docker" in out and len(ap.seen) == n,
              "install_tools in Seatbelt is refused without asking")
        out = await call(s, "start_job", command="sleep 100")
        check(out.startswith("NOT STARTED") and "Apple container or Docker" in out and len(ap.seen) == n,
              "start_job in Seatbelt is refused without asking")
        check((await call(s, "job_output", job_id="job-none")).startswith("ERROR: no job"),
              "job_output of a job that isn't there says so")
        out = await call(s, "install_tools", manager="apt", packages=["http://x/y.deb"])
        check(out.startswith("NOT INSTALLED") and "not a plain apt package name" in out,
              "install_tools refuses what is not a plain package name")

        # Which installs the chat's mode lets through: only Allow all.
        import mcp_sandbox
        mcp_sandbox.ALLOW_FILE = ALLOW
        inst = {"kind": "install", "network": True, "root": True, "powers": [], "use": "apple"}
        ALLOW.write_text(json.dumps({"mode": "like", "granted": {"network": True, "root": True, "powers": []}}))
        like = mcp_sandbox.pre_allowed(inst)
        ALLOW.write_text(json.dumps({"mode": "all"}))
        every = mcp_sandbox.pre_allowed(inst)
        ALLOW.unlink()
        # A reset since the server started: the next run's result says so, once.
        mcp_sandbox.BOX = str(TMP / "reset_chat" / "box")
        (TMP / "reset_chat").mkdir(exist_ok=True)
        marker = TMP / "reset_chat" / "box_reset.json"
        mcp_sandbox.STARTED = time.time() - 5
        marker.write_text(json.dumps({"when": "now", "had": ["nmap", "binwalk"]}))
        first, again = mcp_sandbox.reset_note(), mcp_sandbox.reset_note()
        mcp_sandbox.STARTED = time.time() + 5        # (a reset before the server started: told with the message)
        os.utime(marker)
        before_start = mcp_sandbox.reset_note()
        check(first.startswith("NOTE: the user reset this chat's box") and "(nmap, binwalk)" in first
              and again == "" and before_start == "",
              "a box reset during a reply is told to the model with its next run's result, once")
        check(like == "" and "Allow all" in every and mcp_sandbox.always_asks(dict(inst, use="docker")) != "",
              "an install asks even after Always (each is a new thing); Allow all lets it through, but not in Docker")

        out = await call(s, "list_systems")
        check(out.startswith("standard:") and "kali: Kali Linux (kalilinux/kali-rolling:latest) · installs with apt"
              in out and "arch: Arch Linux (Intel) (archlinux:latest) · installs with pacman · shell bash · Intel "
              "(x86_64) only, through Rosetta" in out and "qemu-<cpu>" in out,
              "list_systems lists the standard images and every system, and how other CPUs' programs run")
        check("OFF" not in out and "turned off" not in out, "...with every emulation turned on, none is said to be off")
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo i", arch="x86_64")
        check(out.startswith("NOT RUN: Intel (x86_64) programs need an Apple container") and len(ap.seen) == n,
              "an Intel run in Seatbelt is refused before asking")
        out = await call(s, "run_code", language="sh", code="echo i", arch="sparc")
        check(out.startswith("NOT RUN: unknown arch 'sparc'"), "so is a CPU it doesn't know")
        n = len(ap.seen)
        out = await call(s, "run_code", language="sh", code="echo k", system="kali")
        check(out.startswith("NOT RUN") and "Kali Linux needs an Apple container or Docker" in out and len(ap.seen) == n,
              "a system in Seatbelt is refused before asking")
        out = await call(s, "run_code", language="sh", code="echo k", system="beos")
        check(out.startswith("NOT RUN: no system 'beos'") and len(ap.seen) == n, "so is a system that isn't there")
        mcp_sandbox.BOX = str(TMP / "needs_box")
        Path(mcp_sandbox.BOX).mkdir(exist_ok=True)
        win = sandbox.find_system("windows")[0]
        before = mcp_sandbox.missing(win)
        (Path(mcp_sandbox.BOX) / "installed.json").write_text(json.dumps(
            [{"manager": "pacman", "packages": ["wine"], "system": "windows"}]))
        check("needs wine installed" in before and 'install_tools(system="windows", manager="pacman", '
              'packages=["wine"])' in before and mcp_sandbox.missing(win) == ""
              and mcp_sandbox.missing(sandbox.find_system("kali")[0]) == "",
              "a run in Windows asks for Wine first, saying how; once installed it goes")
        mcp_sandbox.SYSTEM_FILE = TMP / "system.json"
        mcp_sandbox.SYSTEM_FILE.write_text(json.dumps({"system": "kali"}))
        fixed = mcp_sandbox.pick_system("")
        other = mcp_sandbox.pick_system("ubuntu")
        same = mcp_sandbox.pick_system("kali")
        mcp_sandbox.SYSTEM_FILE.write_text(json.dumps({"system": "standard"}))
        std = mcp_sandbox.pick_system("alpine")
        mcp_sandbox.SYSTEM_FILE.unlink()
        free = mcp_sandbox.pick_system("alpine")
        check(fixed[:2] == (True, sandbox.find_system("kali")[0]) and fixed[2] == "" and same[2] == ""
              and "the user set this chat's system to Kali Linux" in other[2]
              and "standard images" in std[2] and free[:2] == (False, sandbox.find_system("alpine")[0]),
              "a system you set for the chat is every run's; the model can't name another; otherwise it chooses")

        # Emulation is opt-in (Settings › Sandbox, --extras): here, in this process, all of it is off.
        check(sandbox.EXTRAS_ON == set() and sandbox.parse_extras("windows") == set()
              and sandbox.parse_extras("intel, windows,beos") == {"intel", "windows"},
              "emulation starts off; Windows only comes with Intel; unknown names are left out")
        intel_run = mcp_sandbox.pick("kali", "x86_64")
        arch_run = mcp_sandbox.pick("arch", "")
        win_run = mcp_sandbox.pick("windows", "")
        check("Intel (x86_64) programs are turned off in this app" in intel_run[3]
              and "Settings › Sandbox" in intel_run[3] and "Intel (x86_64) programs are turned off" in arch_run[3]
              and "Intel (x86_64) programs and Windows programs (Wine) are turned off" in win_run[3]
              and mcp_sandbox.pick("kali", "")[3] == "",
              "with Intel off, Intel runs and the Intel-only systems are refused, saying where to turn it on")
        refused = {pk: mcp_sandbox.install_tools("apt", [pk]) for pk in ("qemu-user", "qemu-user-static=1:8", "box64")}
        check(all("NOT INSTALLED: other CPUs' programs (emulators) are turned off" in r for r in refused.values())
              and sandbox.package_extras("apt", ["qemu-utils", "nmap"]) == []
              and sandbox.package_extras("apk", ["qemu-riscv64"]) == ["cpus"]
              and sandbox.package_extras("pip", ["qemu"]) == [],
              "with other CPUs off, installing an emulator is refused (QEMU's disk tools aren't emulators)")
        check(sandbox.package_extras("pacman", ["wine"]) == ["windows"]
              and sandbox.package_extras("apt", ["winetricks", "winehq-stable"]) == ["windows"]
              and sandbox.package_extras("apt", ["winexe"]) == []
              and "Windows programs (Wine) are turned off" in mcp_sandbox.install_tools("apt", ["wine64"]),
              "with Windows off, installing Wine is refused anywhere (Samba's winexe isn't Wine)")
        off_list = mcp_sandbox.list_systems()
        check("OFF: needs Intel (x86_64) programs and Windows programs (Wine)" in off_list
              and "Intel (x86_64) programs: turned off by the user." in off_list
              and "Other CPUs' programs (emulators such as qemu-user): turned off" in off_list
              and "Settings › Sandbox" in off_list and "qemu-<cpu>" not in off_list,
              "list_systems tells the model what is turned off, and where the user turns it on")
        sandbox.EXTRAS_ON = {"intel"}
        check(mcp_sandbox.pick("arch", "")[3] == "" and mcp_sandbox.pick("kali", "x86_64")[3] == ""
              and "Windows programs (Wine) are turned off" in mcp_sandbox.pick("windows", "")[3],
              "with Intel on, Intel runs go; Windows still needs its own switch")
        sandbox.EXTRAS_ON = set()

        listing = await call(s, "list_files")
        check("main.sh" in listing, "list_files shows the workspace")
        text = await call(s, "read_file", path="main.sh")
        check("echo shell-ok" in text, "read_file reads from it")
        check("ERROR" in await call(s, "read_file", path="../allow.json"), "read_file stays inside the workspace")
        recent = await call(s, "recent_runs", count=20)
        check("approved run" in recent and "echo second" not in recent and "second" in recent and "NOT RUN" in recent,
              "recent_runs gives the model the runs it may have missed, with their output")
    ap.stop = True


async def lifetime_checks():
    """Stopped while a run waits (Codex ends its servers with each message): its request is taken back.
    Over HTTP (a Codex chat keeps it for the whole chat): a run answered after its client is gone still runs."""
    import subprocess
    from mcp.client.streamable_http import streamablehttp_client
    for f in APPROVALS.glob("*"):
        f.unlink()
    ALLOW.unlink(missing_ok=True)
    proc = subprocess.Popen([sys.executable, str(ROOT / "python" / "mcp_sandbox.py"), "--workspace", str(TMP / "mcp_ws"),
                             "--approvals", str(APPROVALS), "--sandbox", "seatbelt"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL)
    init = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "t", "version": "1"}}}
    proc.stdin.write((json.dumps(init) + "\n").encode())
    proc.stdin.write((json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n").encode())
    proc.stdin.write((json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                                  "params": {"name": "run_code", "arguments": {"language": "sh", "code": "echo x"}}})
                      + "\n").encode())
    proc.stdin.flush()
    for _ in range(100):
        if any(not f.name.endswith((".answer.json", ".result.json")) for f in APPROVALS.glob("*.json")):
            break
        time.sleep(0.05)
    waited = list(APPROVALS.glob("*.json"))
    proc.terminate()
    proc.wait(timeout=5)
    check(waited and not any(APPROVALS.glob("*.json")), "stopped while a run waits, it takes the request back")

    port = socket.socket()
    port.bind(("127.0.0.1", 0))
    number = port.getsockname()[1]
    port.close()
    srv = subprocess.Popen([sys.executable, str(ROOT / "python" / "mcp_sandbox.py"), "--workspace", str(TMP / "mcp_ws"),
                            "--approvals", str(APPROVALS), "--sandbox", "seatbelt", "--http", str(number), "--path", "/p/mcp"],
                           stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", number), 0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        url = f"http://127.0.0.1:{number}/p/mcp"

        # A client that asks for a run and then goes away (as `codex exec` does when its reply ends).
        client = subprocess.Popen([sys.executable, "-c", (
            "import asyncio, sys\n"
            "from mcp import ClientSession\n"
            "from mcp.client.streamable_http import streamablehttp_client\n"
            "async def main():\n"
            "    async with streamablehttp_client(sys.argv[1]) as (r, w, _), ClientSession(r, w) as s:\n"
            "        await s.initialize()\n"
            "        await s.call_tool('run_code', {'language': 'sh', 'code': 'echo late answer'})\n"
            "asyncio.run(main())\n"), url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if any(not f.name.endswith((".answer.json", ".result.json")) for f in APPROVALS.glob("*.json")):
                break
            time.sleep(0.1)
        client.kill()
        client.wait()
        req = next((f for f in APPROVALS.glob("*.json") if not f.name.endswith((".answer.json", ".result.json"))), None)
        if req:
            (APPROVALS / f"{req.stem}.answer.json").write_text(json.dumps({"decision": "allow"}))
        result = None
        for _ in range(100):
            result = next(APPROVALS.glob("*.result.json"), None)
            if result:
                break
            time.sleep(0.1)
        check(req is not None and result is not None and "late answer" in json.loads(result.read_text())["report"],
              "over HTTP, a run allowed after its client stopped waiting still runs, and its report is left for the chat")
        async with streamablehttp_client(url) as (r, w, _), ClientSession(r, w) as s:
            await s.initialize()
            check("late answer" in await call(s, "recent_runs"), "...and the model can get it with recent_runs")
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=10)
        except subprocess.TimeoutExpired:
            srv.kill()


def wiring_checks():
    import codex_agent
    import mcp_delegate
    args = codex_agent.mcp_args([{"name": "sandbox", "command": "python3", "args": ["x"], "tool_timeout": 900}])
    check("mcp_servers.sandbox.tool_timeout_sec=900" in args, "Codex waits long enough for an approval")
    import claude_agent
    os.environ.pop("MCP_TOOL_TIMEOUT", None)
    claude_agent.mcp_config([{"name": "sandbox", "command": "python3", "args": ["x"], "tool_timeout": 900}])
    check(os.environ.get("MCP_TOOL_TIMEOUT") == "900000", "so does Claude Code")
    tagged = mcp_delegate.worker_servers([{"name": "sandbox", "command": "py", "args": ["a"]},
                                          {"name": "files", "command": "py", "args": ["b"]}], "Claude Code · Haiku")
    check(tagged[0]["args"][-2:] == ["--who", "Claude Code · Haiku"] and tagged[1]["args"] == ["b"],
          "a worker's runs say which worker asks")


def docker_checks():
    """Docker (a stand-in CLI): chosen when running, with its limits on the command line; Seatbelt when not."""
    state = TMP / "fake_docker"
    os.environ["AI_CONSOLE_DOCKER"] = str(ROOT / "tests" / "fake_docker.py")
    os.environ["FAKE_DOCKER_DIR"] = str(state)

    def fresh(**env):
        sandbox._docker_seen = (0.0, "")       # (it remembers Docker's state for 10 s)
        for k in ("FAKE_DOCKER_DOWN", "FAKE_DOCKER_OOM"):
            os.environ.pop(k, None)
        os.environ.update(env)

    def runs():
        calls = [json.loads(line) for line in open(state / "calls.jsonl")] if (state / "calls.jsonl").exists() else []
        return [c for c in calls if c[:1] == ["run"]], calls

    ws = TMP / "docker_ws"
    fresh()
    r = sandbox.run("python", "import os; print('in docker', os.environ['HOME'])", str(ws), backend="auto")
    (run_args, *_), calls = runs()
    opt = lambda name: run_args[run_args.index(name) + 1] if name in run_args else None   # noqa: E731
    mounts = [run_args[i + 1] for i, a in enumerate(run_args) if a == "-v"]
    real_ws = os.path.realpath(ws)
    check(r.exit_code == 0 and "in docker" in r.stdout and r.sandbox == "Docker · python:3.13-slim",
          "with Docker running, Automatic runs the code in Docker, and says so")
    check(["pull", "python:3.13-slim"] in calls and "fetched python:3.13-slim first" in sandbox.report(r),
          "...fetching the language's image the first time")
    check(opt("--network") == "none" and "--read-only" in run_args and opt("--user") == f"{os.getuid()}:{os.getgid()}"
          and opt("--cap-drop") == "ALL" and opt("--security-opt") == "no-new-privileges"
          and opt("--pids-limit") == "64" and opt("--memory") == "2048m" and opt("--memory-swap") == "2048m"
          and opt("--tmpfs").startswith("/tmp:") and mounts == [f"{real_ws}:/workspace"]
          and opt("-w") == "/workspace" and f"HOME=/workspace" in run_args and run_args[-1] == "/workspace/main.py"
          and "-p" not in run_args and "--privileged" not in run_args,
          "no network, a read-only system, your user id, no capabilities, limits, only the workspace mounted "
          "(at /workspace: nothing in the container names this Mac's folders)")
    check(["rm", "-f", opt("--name")] in calls, "the container is removed afterwards")
    calls_before = len(calls)
    sandbox.run("python", "print(1)", str(ws), backend="auto")
    check(not any(c[:1] == ["pull"] for c in runs()[1][calls_before:]), "the image is fetched only once")

    folder = TMP / "docker_folder"
    folder.mkdir(exist_ok=True)
    sandbox.run("sh", "echo hi", str(ws), backend="auto", network=True, folder=str(folder))
    last = runs()[0][-1]
    check(last[last.index("--network") + 1] == "bridge"
          and f"{os.path.realpath(folder)}:{os.path.realpath(folder)}" in last,
          "a run allowed the network and a folder gets them, the folder at its own path")
    r = sandbox.run("sh", "echo hi", str(ws), backend="auto", hosts=["pypi.org"])
    check("network scope isn't available in Docker" in r.error, "a network scope says it isn't available in Docker yet")

    def caps_of(a):
        return [a[i + 1] for i, x in enumerate(a) if x == "--cap-add"]
    check(caps_of(runs()[0][0]) == [] and "--cap-drop" in runs()[0][0], "a plain run gets no powers at all")
    sandbox.run("python", "print(1)", str(ws), backend="auto", powers=["net_raw"])
    last = runs()[0][-1]
    check(last[last.index("--user") + 1] == "0:0" and caps_of(last) == ["NET_RAW"],
          "in Docker a power means root, with only that power (Docker can't give powers to another user)")
    sandbox.run("python", "print(1)", str(ws), backend="auto", root=True, powers=["ptrace"])
    last = runs()[0][-1]
    check(last[last.index("--user") + 1] == "0:0" and "SYS_PTRACE" in caps_of(last) and "CHOWN" in caps_of(last)
          and "SYS_ADMIN" not in caps_of(last) and "--privileged" not in last
          and last[last.index("--security-opt") + 1] == "no-new-privileges",
          "root gets root's usual container powers plus what it asked for, never all of them")
    perms = sandbox.permissions("docker", "Docker · python:3.13-slim", network=False, folder="", root=False,
                                powers=["net_raw"], timeout=60)
    who = next(x for x in perms if x["label"] == "Runs as")
    powers_shown = [x for x in perms if x["label"] == "Powers"]
    check(who["warn"] and who["value"].startswith("root (Docker gives powers only to root)")
          and [x["value"] for x in powers_shown] == [sandbox.POWERS["net_raw"][1]] and powers_shown[0]["warn"]
          and any(x["label"] == "Note" and "weaker wall" in x["value"] for x in perms),
          "the permissions say a power in Docker is root, and that root in Docker is a weaker wall")

    # Installs: as root with the network, then kept as the chat's box (an image of its own).
    box = TMP / "docker_box"
    check(not sandbox.run("python", "print(1)", str(ws), backend="auto", box=str(box)).note.endswith("box"),
          "a chat that installed nothing runs from the plain image")
    r = sandbox.install("apt", ["nmap"], str(ws), str(box), backend="auto")
    calls = runs()[1]
    inst = runs()[0][-1]
    tag = sandbox.docker_box_tag(str(box), "python:3.13-slim")
    check(r.exit_code == 0 and not r.error and inst[inst.index("--user") + 1] == "0:0"
          and inst[inst.index("--network") + 1] == "bridge" and "--read-only" not in inst
          and "CHOWN" in caps_of(inst) and inst[-2:] == ["-c", sandbox.install_command("apt", ["nmap"])]
          and any(c[:1] == ["commit"] and c[-1] == tag for c in calls),
          "a Docker install runs as root with the network, and is kept as the chat's box image")
    check(json.loads((box / "docker_images.json").read_text()) == [tag], "...and the box remembers its image")
    r = sandbox.run("bash", "echo boxed", str(ws), backend="auto", box=str(box))
    last = runs()[0][-1]
    check(tag in last and "--read-only" in last and last[last.index("--network") + 1] == "none"
          and last[last.index("--user") + 1] == f"{os.getuid()}:{os.getgid()}" and "in this chat's box" in r.note,
          "later runs start from the box, still read-only, as you, without the network")

    t0 = time.monotonic()
    r = sandbox.run("python", "import time; time.sleep(30)", str(ws), backend="auto", timeout=2)
    check(r.stopped.startswith("time limit") and time.monotonic() - t0 < 10
          and any(c[:1] == ["kill"] for c in runs()[1]), "the time limit stops the container")
    fresh(FAKE_DOCKER_OOM="1")
    r = sandbox.run("python", "print(1)", str(ws), backend="auto")
    check(r.stopped.startswith("memory limit"), "a container killed for memory says so")

    fresh(FAKE_DOCKER_DOWN="1")
    r = sandbox.run("python", "print('fell back')", str(ws), backend="auto")
    check(r.sandbox == "macOS Seatbelt" and "fell back" in r.stdout and "Docker is not running" in sandbox.report(r),
          "with Docker not running, Automatic uses Seatbelt and says why")
    r = sandbox.run("python", "print(1)", str(ws), backend="docker")
    check(r.exit_code is None and "Docker is not running" in r.error, "...and Docker only refuses, saying why")
    fresh()
    r = sandbox.run("zsh", "echo z", str(ws), backend="auto")
    check(r.sandbox == "macOS Seatbelt" and "z" in r.stdout, "a language Docker has no image for runs in Seatbelt")
    n = len(runs()[0])
    r = sandbox.run("python", "print('sb')", str(ws), backend="seatbelt")
    check(r.sandbox == "macOS Seatbelt" and len(runs()[0]) == n, "Seatbelt only never uses Docker")
    for k in ("AI_CONSOLE_DOCKER", "FAKE_DOCKER_DIR", "FAKE_DOCKER_DOWN", "FAKE_DOCKER_OOM"):
        os.environ.pop(k, None)
    sandbox._docker_seen = (0.0, "")


def apple_checks():
    """Apple containers (a stand-in helper): first on Automatic once set up; what each run is given."""
    state = TMP / "fake_vm"
    vm_dir = TMP / "vm"
    sandbox.VM_HELPER = str(ROOT / "tests" / "fake_vm.py")
    sandbox.VM_DIR = str(vm_dir)
    os.environ["FAKE_VM_DIR"] = str(state)
    os.environ["AI_CONSOLE_DOCKER"] = str(ROOT / "tests" / "fake_docker.py")   # (Docker: not running)
    os.environ["FAKE_DOCKER_DIR"] = str(TMP / "fake_docker_apple")
    os.environ["FAKE_DOCKER_DOWN"] = "1"

    def fresh():
        sandbox._apple_seen = (0.0, "")
        sandbox._docker_seen = (0.0, "")

    def runs():
        calls = [json.loads(x) for x in open(state / "calls.jsonl")] if (state / "calls.jsonl").exists() else []
        return [c for c in calls if c[:1] == ["run"]]

    ws = TMP / "apple_ws"
    kernel = sandbox.vm_kernel()
    fresh()
    check(sandbox.apple_state() == "not set up", "without its kernel, Apple containers are \"not set up\"")
    r = sandbox.run("python", "print('seatbelt then')", str(ws), backend="auto")
    check(r.sandbox == "macOS Seatbelt" and "Apple containers are not set up" in sandbox.report(r),
          "...and Automatic uses another sandbox, saying why")
    r = sandbox.run("python", "print(1)", str(ws), backend="apple")
    check(r.exit_code is None and "not set up" in r.error, "Apple containers only refuses until they are set up")

    vm_dir.mkdir(parents=True, exist_ok=True)
    (vm_dir / kernel["file"]).write_bytes(b"k" * 1000)
    fresh()
    r = sandbox.run("python", "import os; print('in the vm', os.environ['HOME'])", str(ws), backend="auto")
    args = runs()[-1]
    opt = lambda name: args[args.index(name) + 1] if name in args else None   # noqa: E731
    real_ws = os.path.realpath(ws)
    check(r.exit_code == 0 and "in the vm" in r.stdout and r.sandbox == "Apple container · python:3.13-slim",
          "once set up, Automatic runs the code in an Apple container, and says so")
    check(opt("--kernel") == str(vm_dir / kernel["file"]) and opt("--init") == kernel["init_image"]
          and opt("--image") == "docker.io/library/python:3.13-slim"
          and opt("--workdir") == "/workspace" and opt("--workspace") == real_ws
          and "HOME=/workspace" in args and args[-1] == "/workspace/main.py"
          and opt("--uid") == str(os.getuid()) and opt("--memory") == "2048" and opt("--root") == str(vm_dir / "store"),
          "the VM gets the kernel, the init image, the language's image, the workspace, your user id and limits")
    check("--network" not in args and "--share" not in args, "...and no network, and no other folder")
    check("fetched python:3.13-slim first" in sandbox.report(r) and "aiconsole-vm:" not in r.stderr,
          "its first run says the image was fetched; the helper's own lines are not the program's")
    folder = TMP / "apple_folder"
    folder.mkdir(exist_ok=True)
    sandbox.run("sh", "echo hi", str(ws), backend="apple", network=True, folder=str(folder))
    args = runs()[-1]
    check("--network" in args and args[args.index("--share") + 1] == os.path.realpath(folder),
          "a run allowed the network and a folder gets them")
    check("--cap" not in args, "a plain run gets no powers in the VM")
    r = sandbox.run("sh", "echo hi", str(ws), backend="apple", hosts=["pypi.org"])
    args = runs()[-1]
    sock = args[args.index("--socket") + 1] if "--socket" in args else ""
    tail = args[args.index("--") + 1:]
    check("--network" not in args and sock.endswith(":" + sandbox.GUEST_PROXY_SOCKET) and
          args[args.index("--ro-share") + 1] == f"{sandbox.NETFWD_DIR}:{sandbox.GUEST_NETFWD_DIR}" and
          "HTTPS_PROXY=http://127.0.0.1:3128" in args and
          tail[:4] == [f"{sandbox.GUEST_NETFWD_DIR}/netfwd-linux-arm64", "3128", sandbox.GUEST_PROXY_SOCKET, "--"] and
          r.network == "it reached nothing", "a run with a network scope gets no network, only the proxy's socket and netfwd")
    check((sandbox.NETFWD_DIR / "netfwd-linux-arm64").is_file() and (sandbox.NETFWD_DIR / "netfwd-linux-x86_64").is_file(),
          "netfwd is there for Linux on arm64 and x86-64")
    sandbox.run("python", "print(1)", str(ws), backend="apple", powers=["net_raw", "ptrace"])
    args = runs()[-1]
    caps = [args[i + 1] for i, x in enumerate(args) if x == "--cap"]
    check(args[args.index("--uid") + 1] == str(os.getuid()) and caps == ["NET_RAW", "SYS_PTRACE"],
          "a power in a VM is given to your user, not root, and only that power")
    sandbox.run("python", "print(1)", str(ws), backend="apple", root=True)
    args = runs()[-1]
    caps = [args[i + 1] for i, x in enumerate(args) if x == "--cap"]
    check(args[args.index("--uid") + 1] == "0" and "CHOWN" in caps and "SYS_ADMIN" not in caps,
          "root in a VM is root with root's usual container powers")
    perms = sandbox.permissions("apple", "Apple container · python:3.13-slim", network=True, folder="", root=False,
                                powers=["net_raw", "ptrace"], timeout=30)
    by = {x["label"]: x for x in perms}
    shown = [(x["label"], x["warn"]) for x in perms]
    check(shown == [("Sandbox", False), ("Network", True), ("Runs as", False), ("Powers", True), ("Powers", True),
                    ("Your files", False), ("Limits", False)]
          and by["Runs as"]["value"] == "you (not root)" and by["Limits"]["value"].startswith("stops after 30 s"),
          "the permissions list every line, and each power on its own line, marked: not one mark on a list")
    perms = sandbox.permissions("apple", "x", network=False, folder="", root=True, powers=["net_raw", "ptrace"],
                                timeout=30)
    check([(x["label"], x["value"], x["warn"]) for x in perms if x["label"] in ("Runs as", "Powers")] ==
          [("Runs as", "root", True), ("Powers", "root's usual powers in a container", False),
           ("Powers", sandbox.POWERS["ptrace"][1], True)],
          "root is marked once; a power root already has is not listed again, one it lacks is")
    box = TMP / "apple_box"
    sandbox.run("python", "print(1)", str(ws), backend="apple", box=str(box))
    check("--layer" not in runs()[-1], "a chat that installed nothing runs from the plain image, read-only")
    r = sandbox.install("apt", ["nmap", "binwalk"], str(ws), str(box), backend="apple")
    args = runs()[-1]
    caps = [args[i + 1] for i, x in enumerate(args) if x == "--cap"]
    layer = sandbox.box_layer(str(box), "python:3.13-slim")
    check(r.exit_code == 0 and not r.error and args[args.index("--layer") + 1] == str(layer)
          and "--network" in args and args[args.index("--uid") + 1] == "0" and "CHOWN" in caps
          and args[-3:] == ["sh", "-c", sandbox.install_command("apt", ["nmap", "binwalk"])] and layer.exists(),
          "an Apple install runs as root with the network, into the chat's box (its layer, made then)")
    r = sandbox.run("bash", "echo boxed", str(ws), backend="apple", box=str(box))
    args = runs()[-1]
    check(args[args.index("--layer") + 1] == str(layer) and "--network" not in args
          and args[args.index("--uid") + 1] == str(os.getuid()) and "--cap" not in args
          and "in this chat's box" in sandbox.report(r),
          "later runs use the box, as you, with no network and no powers, and say so")
    sandbox.run("javascript", "1", str(ws), backend="apple", box=str(box))
    check("--layer" not in runs()[-1], "javascript has a box of its own: an apt install is not in it")
    os.environ["FAKE_VM_INSTALL_FAILS"] = "1"
    r = sandbox.install("apt", ["nosuchpkg"], str(ws), str(TMP / "apple_box2"), backend="apple")
    os.environ.pop("FAKE_VM_INSTALL_FAILS")
    check(r.exit_code == 100 and "Unable to locate" in r.stderr, "a failed install says why")
    for bad in (["https://x.example/t.deb"], ["-o", "APT::x"], ["../etc"], ["a;rm -rf /"]):
        check("not a plain apt package name" in sandbox.install_refused("apt", bad), f"refused: {bad[0]}")
    check("can't install with 'brew'" in sandbox.install_refused("brew", ["x"])
          and "not a plain pip" in sandbox.install_refused("pip", ["git+https://x"])
          and sandbox.install_refused("pip", ["requests==2.32.3"]) == ""
          and sandbox.install_refused("npm", ["@scope/pkg@1.2"]) == "",
          "plain names (with a version) pass; other managers and URLs don't")
    check(sandbox.install("apt", ["nmap"], str(ws), str(box), backend="seatbelt").error.startswith(
          "installing tools needs an Apple container or Docker"), "Seatbelt can't install")
    perms = sandbox.install_permissions("apple", "Apple container · python:3.13-slim", "apt", ["nmap", "gdb"])
    check([x["value"] for x in perms if x["label"] == "Installs"] == ["nmap (apt)", "gdb (apt)"]
          and any(x["label"] == "From" and "deb.debian.org" in x["value"] for x in perms)
          and all(x["warn"] for x in perms if x["label"] in ("Network", "Runs as"))
          and any(x["label"] == "Keeps it" for x in perms),
          "an install lists each package, where it comes from, root and the network for it, and that it stays")
    check(sandbox.box_size(str(box)) >= 0 and sandbox.box_size("") == 0, "a box's size can be read")

    # Systems: a Linux of the model's (or the chat's) choosing instead of the language's image.
    there = sandbox.systems()
    kali, _ = sandbox.find_system("kali")
    alpine, _ = sandbox.find_system("Alpine Linux")
    check({"kali", "ubuntu", "debian", "alpine", "fedora", "opensuse"} <= set(there)
          and kali.image == "kalilinux/kali-rolling:latest" and kali.manager == "apt"
          and alpine.manager == "apk" and alpine.shell == "sh",
          "the app's systems are listed, found by id or by name")
    check(sandbox.find_system("") == (None, "") and sandbox.find_system("standard") == (None, "")
          and "no system 'beos'" in sandbox.find_system("beos")[1],
          "no system (or \"standard\") is the language's own image; an unknown one is refused")
    check(sandbox.image_ref("python:3.13-slim") == "docker.io/library/python:3.13-slim"
          and sandbox.image_ref("kalilinux/kali-rolling:latest") == "docker.io/kalilinux/kali-rolling:latest"
          and sandbox.image_ref("alpine") == "docker.io/library/alpine:latest"
          and sandbox.image_ref("ghcr.io/o/i:1") == "ghcr.io/o/i:1"
          and sandbox.image_ref("localhost:5000/x") == "localhost:5000/x:latest",
          "images are named in full for Apple's library: Docker Hub's library, other accounts, other registries")
    mine = TMP / "my_systems.json"
    mine.write_text(json.dumps({"systems": [
        {"id": "arch", "name": "Arch", "image": "menci/archlinuxarm:base", "manager": "pacman",
         "source": "Arch Linux ARM's mirrors"},
        {"id": "kali", "name": "My Kali", "image": "kalilinux/kali-last-release", "manager": "apt"},
        {"id": "bad", "image": "--privileged", "manager": "apt"},
        {"id": "bad2", "image": "x", "manager": "brew"},
        {"id": "standard", "image": "x", "manager": "apt"}]}))
    sandbox.USER_SYSTEMS = str(mine)
    there = sandbox.systems()
    _, bad = sandbox._load_systems(str(mine), True)
    check(there["arch"].own and there["arch"].manager == "pacman" and there["kali"].name == "My Kali"
          and "bad" not in there and "bad2" not in there and len(bad) == 3,
          "the user's own systems are added (one may replace the app's); ones that aren't safe to use are left out")
    sandbox.USER_SYSTEMS = ""
    check(sandbox.install_refused("apk", ["nmap"], alpine) == "" and sandbox.install_refused("pip", ["x"], alpine) == ""
          and "can't install with 'apt'" in sandbox.install_refused("apt", ["nmap"], alpine)
          and "apk is for Alpine Linux" in sandbox.install_refused("apk", ["nmap"])
          and "not a plain apk" in sandbox.install_refused("apk", ["--allow-untrusted"], alpine),
          "a system installs with its own manager (and pip, npm); the standard images say which system has another")
    check(sandbox.install_command("apk", ["nmap"], alpine) == "apk add --no-cache -q nmap"
          and "--break-system-packages" in sandbox.install_command("pip", ["requests"], kali)
          and "--break-system-packages" not in sandbox.install_command("pip", ["requests"]),
          "each manager's command; pip in a system's own Python is allowed to install (the box is the chat's)")
    r = sandbox.run("python", "print('kali run')", str(ws), backend="apple", box=str(box), system=kali)
    args = runs()[-1]
    check(r.exit_code == 0 and "kali run" in r.stdout and args[args.index("--image") + 1] ==
          "docker.io/kalilinux/kali-rolling:latest" and r.sandbox == "Apple container · kalilinux/kali-rolling:latest"
          and "--layer" not in args,
          "a run in a system uses its image (and not another image's box), and says so")
    r = sandbox.install("apk", ["nmap"], str(ws), str(box), backend="apple", system=alpine)
    args = runs()[-1]
    layer = sandbox.box_layer(str(box), "alpine:3")
    check(r.exit_code == 0 and args[args.index("--layer") + 1] == str(layer) and args[-1] == "apk add --no-cache -q nmap"
          and args[args.index("--image") + 1] == "docker.io/library/alpine:3",
          "an install in a system goes into that system's own box")
    sandbox.run("sh", "echo boxed", str(ws), backend="apple", box=str(box), system=alpine)
    check(runs()[-1][runs()[-1].index("--layer") + 1] == str(layer), "...which its later runs use")
    r = sandbox.run("bash", "exit 127", str(ws), backend="apple", system=alpine)
    check("ask for it with install_tools (manager apk)" in sandbox.report(r),
          "\"not found\" in a system says how to install what is missing")
    os.environ["FAKE_VM_NO_PROGRAM"] = "1"
    r = sandbox.run("python", "print(1)", str(ws), backend="apple", system=kali)
    os.environ.pop("FAKE_VM_NO_PROGRAM")
    check(r.error.startswith("python3 is not in Kali Linux yet: ask for it with install_tools (manager apt"),
          "a program a system lacks says how to get it")
    r = sandbox.run("python", "print(1)", str(ws), backend="seatbelt", system=kali)
    check("Kali Linux needs an Apple container or Docker" in r.error, "Seatbelt can't run a system")
    perms = sandbox.install_permissions("apple", "x", "apk", ["nmap"], system=alpine)
    check(any(x["label"] == "System" and x["value"].startswith("Alpine Linux (alpine:3)") for x in perms)
          and any(x["label"] == "From" and "alpinelinux.org" in x["value"] for x in perms),
          "an install's card names the system and its own package servers")
    perms = sandbox.permissions("apple", "x", network=False, folder="", root=False, powers=[], timeout=5,
                                system=kali, image=kali.image, fixed=True)
    check(perms[1] == {"label": "System", "warn": False,
                       "value": "Kali Linux (kalilinux/kali-rolling:latest) · set for this chat by you"}
          and not any(x["label"] == "System" for x in sandbox.permissions(
              "apple", "x", network=False, folder="", root=False, powers=[], timeout=5)),
          "a run's card names its system (and that you set it), right after the sandbox; a plain run has no line")
    # Emulation: a system's Intel variant through Rosetta, with a box of its own.
    arch_sys, _ = sandbox.find_system("arch")
    check(sandbox.pick_arch("") == ("arm64", "") and sandbox.pick_arch("amd64") == ("x86_64", "")
          and sandbox.pick_arch("Intel") == ("x86_64", "") and "qemu-user" in sandbox.pick_arch("mips")[1]
          and sandbox.pick_arch("", arch_sys) == ("x86_64", "")
          and "Intel (x86_64) only" in sandbox.pick_arch("arm64", arch_sys)[1],
          "a run is for this Mac's CPU unless it asks for Intel (or the system is Intel only); others point to QEMU")
    sandbox._rosetta_seen = (0.0, "")
    r = sandbox.run("bash", "echo intel", str(ws), backend="apple", box=str(box), system=kali, arch="x86_64")
    args = runs()[-1]
    check(r.exit_code == 0 and "intel" in r.stdout and args[args.index("--platform") + 1] == "linux/amd64"
          and args[args.index("--image") + 1] == "docker.io/kalilinux/kali-rolling:latest"
          and r.sandbox == "Apple container · kalilinux/kali-rolling:latest (Intel, through Rosetta)",
          "an Intel run asks the helper for the image's Intel variant, and says so")
    r = sandbox.install("apt", ["nmap"], str(ws), str(box), backend="apple", system=kali, arch="x86_64")
    args = runs()[-1]
    intel_layer = sandbox.box_layer(str(box), kali.image, "x86_64")
    check(r.exit_code == 0 and args[args.index("--layer") + 1] == str(intel_layer)
          and intel_layer.name == "kalilinux-kali-rolling-latest-amd64.ext4"
          and intel_layer != sandbox.box_layer(str(box), kali.image),
          "the Intel variant has a box of its own")
    sandbox.run("bash", "true", str(ws), backend="apple", system=arch_sys)
    check(runs()[-1][runs()[-1].index("--platform") + 1] == "linux/amd64", "an Intel-only system always runs as Intel")
    sandbox.run("bash", "true", str(ws), backend="apple", system=kali)
    check("--platform" not in runs()[-1], "...and the others as this Mac's own")
    sh_job, _ = sandbox.start_job("j5", "echo j", str(ws), str(TMP / "apple_jobs"), backend="apple", arch="x86_64")
    sandbox.finish_job(sh_job)
    check(runs()[-1][runs()[-1].index("--platform") + 1] == "linux/amd64", "a job can be Intel too")
    os.environ["FAKE_VM_NO_ROSETTA"] = "1"
    sandbox._rosetta_seen = (0.0, "")
    r = sandbox.run("bash", "true", str(ws), backend="apple", arch="x86_64")
    os.environ.pop("FAKE_VM_NO_ROSETTA")
    sandbox._rosetta_seen = (0.0, "")
    check("Rosetta is not installed on this Mac" in r.error and "softwareupdate --install-rosetta" in r.error,
          "without Rosetta an Intel run is refused, saying how the user can install it (never installed from here)")
    check("need an Apple container" in sandbox.arch_refused("docker", "x86_64")
          and "need an Apple container" in sandbox.arch_refused("seatbelt", "x86_64")
          and sandbox.arch_refused("docker", "arm64") == "",
          "Intel runs only in Apple containers: not Docker, not Seatbelt")
    perms = sandbox.permissions("apple", "x", network=False, folder="", root=False, powers=[], timeout=5,
                                system=kali, image=kali.image, arch="x86_64")
    check([x["label"] for x in perms[:3]] == ["Sandbox", "System", "CPU"] and "Rosetta" in perms[2]["value"]
          and not any(x["label"] == "CPU" for x in sandbox.permissions(
              "apple", "x", network=False, folder="", root=False, powers=[], timeout=5)),
          "an Intel run's card says so (CPU), after its system; a native run has no line")
    # Windows programs: Wine, a system with its own variables, a package it needs, and hooks.
    win, _ = sandbox.find_system("windows")
    check(win.arch == "x86_64" and win.needs == ("wine",) and ("WINEPREFIX", "/opt/wine") in win.env
          and win.after_run == "wineserver -w",
          "the Windows system is Wine in Intel Arch Linux, with its variables, what it needs and its hooks")
    cmd = sandbox.install_command("pacman", ["wine"], win)
    check(cmd.endswith(f"install -d -m 700 -o {os.getuid()} -g {os.getgid()} /opt/wine /opt/wine-run")
          and "--assume-installed NTSYNC-MODULE=1" in cmd and "--disable-sandbox" in cmd,
          "its install makes Wine's folders yours (in the box), and never pulls in a kernel")
    script = sandbox.shell_script("wine x.exe", system=win)
    check("wineserver -w >/dev/null 2>&1; pwd" in script and "|WINEPREFIX|" in script
          and "wineserver" not in sandbox.shell_script("ls"),
          "its shell commands end once Wine has saved its state, and its variables stay its own")
    check("wineserver -w" in sandbox.shell_script("wine y.exe", save=False, system=win),
          "...jobs too")
    sandbox.run("bash", "true", str(ws), backend="apple", system=win)
    args = runs()[-1]
    check("WINEPREFIX=/opt/wine" in args and args[args.index("--platform") + 1] == "linux/amd64",
          "a run in it gets its variables, as Intel")
    bad_sys = TMP / "bad_systems.json"
    bad_sys.write_text(json.dumps({"systems": [
        {"id": "e1", "image": "x", "manager": "apt", "env": {"lower": "x"}},
        {"id": "e2", "image": "x", "manager": "apt", "needs": ["--opt"]},
        {"id": "e3", "image": "x", "manager": "apt", "after_run": "a\nb"},
        {"id": "ok", "image": "x", "manager": "apt", "env": {"OK_1": "v"}, "needs": ["wine"]}]}))
    got, bad = sandbox._load_systems(str(bad_sys), True)
    check([x.id for x in got] == ["ok"] and len(bad) == 3, "a system's variables, needs and hooks are checked")
    sh_ws = TMP / "sh_shell"
    sh_ws.mkdir(exist_ok=True)
    for shell in ("/bin/sh", "/bin/bash"):
        import subprocess as sp
        env = {"HOME": str(sh_ws), "PATH": "/usr/bin:/bin"}
        sp.run([shell, "-c", sandbox.shell_script("mkdir -p d && cd d && export STEP=one")], env=env)
        out = sp.run([shell, "-c", sandbox.shell_script("echo $STEP $(basename $PWD)")], env=env,
                     capture_output=True, text=True).stdout
        kept = (sh_ws / ".shell" / "env").read_text()
        check(out.strip() == "one d" and "declare -x" not in kept, f"the shell keeps its folder and variables in {shell}")

    # Long jobs: in the background, each in a sandbox of its own, with a copy of the box.
    jobs = TMP / "apple_jobs"
    job, why = sandbox.start_job("j1", "for i in 1 2 3 4 5 6 7 8 9 10; do echo tick $i; sleep 0.3; done",
                                 str(ws), str(jobs), box=str(box), backend="apple")
    time.sleep(1.2)                       # (it starts in the background: its command line is logged then)
    args = runs()[-1]
    seen = sandbox.job_output(job)
    running = json.loads((jobs / "j1.json").read_text())["state"]
    check(job and running == "running" and "tick 1" in seen and job.proc.poll() is None
          and args[args.index("--layer") + 1] == str(jobs / "j1.ext4") and "--network" not in args,
          "a job runs in the background, its output readable as it comes, in its own copy of the box")
    sandbox.stop_job(job, "stopped by the user")
    end = sandbox.finish_job(job)
    check(end["state"] == "stopped" and end["why"] == "stopped by the user" and job.proc.poll() is not None
          and not (jobs / "j1.ext4").exists() and json.loads((jobs / "j1.json").read_text())["state"] == "stopped",
          "Stop ends it at once and says so; its copy of the box goes")
    job, _ = sandbox.start_job("j2", "echo done-quick; exit 3", str(ws), str(jobs), backend="apple")
    end = sandbox.finish_job(job)
    sh_job, _ = sandbox.start_job("j4", "echo in-alpine", str(ws), str(jobs), backend="apple", system=alpine)
    sandbox.finish_job(sh_job)
    args = runs()[-1]
    check(args[args.index("--image") + 1] == "docker.io/library/alpine:3" and args[-2] == "sh"
          and "in-alpine" in sandbox.job_output(sh_job),
          "a job in a system without bash runs with sh, in that system")
    check(end["state"] == "failed" and end["exit_code"] == 3 and "done-quick" in sandbox.job_output(job),
          "a job that ends by itself keeps its exit code and output")
    check(sandbox.start_job("j3", "true", str(ws), str(jobs), backend="seatbelt")[0] is None,
          "Seatbelt can't run long jobs")
    r = sandbox.run("python", "import time; time.sleep(30)", str(ws), backend="apple", timeout=1)
    check(r.stopped.startswith("time limit"), "the time limit stops it")
    os.environ["FAKE_VM_OOM"] = "1"
    r = sandbox.run("python", "print(1)", str(ws), backend="apple")
    os.environ.pop("FAKE_VM_OOM")
    check(r.stopped.startswith("memory limit"), "a VM out of memory says so")
    r = sandbox.run("zsh", "echo z", str(ws), backend="auto")
    check(r.sandbox == "macOS Seatbelt" and "no image for zsh" in sandbox.report(r),
          "zsh (no image) runs in Seatbelt, and says why")
    os.environ["FAKE_VM_UNSUPPORTED"] = "1"
    fresh()
    check(sandbox.apple_state() == "unsupported" and sandbox.choose("auto", "python")[0] == "seatbelt",
          "on a Mac that can't run them, they are not used")
    os.environ.pop("FAKE_VM_UNSUPPORTED")
    sandbox.VM_HELPER = ""
    fresh()
    check(sandbox.apple_state() == "missing", "without the helper, neither")
    for k in ("FAKE_VM_DIR", "AI_CONSOLE_DOCKER", "FAKE_DOCKER_DIR", "FAKE_DOCKER_DOWN"):
        os.environ.pop(k, None)
    sandbox.VM_DIR = ""
    fresh()



def backend_checks():
    """The sandboxes behind one interface: a new backend (as a plugin's will be) is one more
    entry in BACKENDS, chosen, named and run like the built-in ones."""
    print("backends")
    check(list(sandbox.BACKENDS) == ["apple", "docker", "seatbelt"]
          and [sandbox.BACKENDS[b].isolation for b in sandbox.AUTO_ORDER] == ["vm", "container", "process"]
          and sandbox.linux_names() == "an Apple container or Docker",
          "the three sandboxes are backends, each saying how it isolates")
    seen = []

    class Remote(sandbox.Backend):
        id, title, name, isolation, linux = "remote", "Remote box", "a remote box", "vm", True

        def execute(self, res, image, program, script, ws, writable, *, arch, **how):
            seen.append((image, program, script.name, how["network"], how["as_root"]))
            res.exit_code, res.stdout = 0, "from afar\n"
            return res

    sandbox.BACKENDS["remote"] = Remote()
    try:
        ws = TMP / "remote_ws"
        r = sandbox.run("python", "print(1)", str(ws), backend="remote")
        kali = sandbox.find_system("kali")[0]
        r2 = sandbox.run("bash", "id", str(ws), backend="remote", system=kali, root=True)
        check(sandbox.choose("remote", "python") == ("remote", "") and r.exit_code == 0 and r.stdout == "from afar\n"
              and r.sandbox == "Remote box · python:3.13-slim" and seen[0][:4] == ("python:3.13-slim", "python3",
                                                                                     "main.py", False)
              and r2.exit_code == 0 and seen[1][0] == kali.image and seen[1][4] is True,
              "a new backend runs code, systems and root with nothing else changed")
        check(sandbox.linux_names() == "an Apple container or Docker or a remote box"
              and "Intel (x86_64) programs need an Apple container, with Rosetta: this run would use Remote box"
              == sandbox.arch_refused("remote", "x86_64")
              and sandbox.choose("remote", "zsh")[1].startswith("Remote box can't run 'zsh'"),
              "...and what it can't do is said by its name")
    finally:
        del sandbox.BACKENDS["remote"]



def plugin_checks():
    """A plugin's systems and switches, from the folders the app passes (--plugin)."""
    print("plugins")
    d = TMP / "plugin_toolbox"
    d.mkdir(exist_ok=True)
    (d / "plugin.json").write_text(json.dumps({
        "manifest": 1, "id": "tester.toolbox", "name": "Toolbox", "version": "0.1.0", "api": "0.1",
        "contributes": [
            {"kind": "system", "version": 1, "id": "re-tools",
             "system": {"name": "RE tools", "image": "debian:stable-slim", "manager": "apt"}},
            {"kind": "system", "version": 1, "id": "broken", "system": {"name": "Broken", "image": "not an image!",
                                                                         "manager": "apt"}},
            {"kind": "switch", "version": 1, "id": "gpu", "name": "GPU programs", "packages": ["cuda*"]},
            {"kind": "system", "version": 2, "id": "later", "system": {"image": "x", "manager": "apt"}}]}))
    sandbox.PLUGIN_DIRS = [str(d)]
    try:
        tools, _ = sandbox.find_system("re-tools")
        import mcp_sandbox
        listing = mcp_sandbox.list_systems()
        check(tools is not None and tools.plugin == "Toolbox" and not tools.own
              and sandbox.find_system("broken")[0] is None and sandbox.find_system("later")[0] is None
              and "re-tools: RE tools (debian:stable-slim)" in listing and "from the Toolbox plugin" in listing,
              "a plugin's systems are offered, marked with it (a broken one, or a newer version, left out)")
        check("gpu" in sandbox.switches() and sandbox.package_extras("apt", ["cuda-toolkit"]) == ["gpu"]
              and "GPU programs are turned off" in sandbox.extras_refused(["gpu"])
              and sandbox.parse_extras("gpu") == {"gpu"},
              "...and its switches, which gate installs like the app's own")
    finally:
        sandbox.PLUGIN_DIRS = []
    check(sandbox.find_system("re-tools")[0] is None and "gpu" not in sandbox.switches(),
          "without the plugin, neither")



def plugin_backend_checks():
    """A plugin's sandbox (docs/plugin-protocol.md section 7), registered as the app passes it
    (--backend-plugin), driven through its own program: the SDK's reference, seatbelt-box."""
    print("plugin sandboxes")
    box_dir = ROOT / "sdk" / "examples" / "seatbelt-box"
    manifest = json.loads((box_dir / "plugin.json").read_text())
    bid = next(c["id"] for c in manifest["contributes"] if c["kind"] == "sandbox-backend")
    sandbox.SDK_DIR = str(ROOT / "sdk" / "python")
    data = TMP / "plugin-data"
    try:
        check(sandbox.register_plugin_backend(f"{bid}={box_dir}", str(data)) == ""
              and "is taken" in sandbox.register_plugin_backend(f"{bid}={box_dir}", str(data))
              and "can't read" in sandbox.register_plugin_backend(f"x={TMP / 'nowhere'}", str(data))
              and isinstance(sandbox.BACKENDS[bid], sandbox.PluginBackend),
              "a plugin's sandbox is registered once, from its folder (a missing one is refused, saying so)")
        b = sandbox.BACKENDS[bid]
        ws = TMP / "plugin_ws"
        r = sandbox.run("python", "print(6*7)", str(ws), backend=bid)
        check(r.exit_code == 0 and r.stdout.strip() == "42" and r.sandbox.endswith(f"(the {b.plugin} plugin's)")
              and sandbox.choose(bid, "python") == (bid, ""),
              "a run goes through the plugin's program, and says whose sandbox ran it")
        lines = sandbox.permissions(bid, r.sandbox, network=False, folder="", root=False, powers=[], timeout=10)
        check(any(x["label"] == "Isolation" and x["warn"] and b.plugin in x["value"] for x in lines),
              "its card says how it isolates, as the plugin describes it (marked)")
        kali = sandbox.find_system("kali")[0]
        check("needs an Apple container or Docker" in sandbox.run("bash", "true", str(ws), backend=bid, system=kali).error
              and "root and special powers need" in sandbox.run("bash", "true", str(ws), backend=bid, root=True).error
              and "can't run 'ruby'" in sandbox.choose(bid, "ruby")[1]
              and "installing tools needs" in sandbox.install("apt", ["jq"], str(ws), str(TMP / "pbox"), backend=bid).error,
              "what it can't do is refused by what it says it can (not Linux: no systems, root or installs)")
        job, why = sandbox.start_job("pj1", "for i in 1 2 3; do echo line$i; done", str(ws), str(TMP / "pjobs"),
                                     backend=bid, box="", timeout=30)
        ended = None
        if job:
            job.proc.wait(timeout=60)
            ended = sandbox.finish_job(job)
        out = sandbox.job_output(job) if job else why
        check(job is not None and ended and ended["state"] == "done" and "line3" in out
              and not (TMP / "pjobs" / "pj1.plugin.json").exists(),
              "a background job runs in it too, its output written as it comes, cleaned up after")
        check("can't be used now" in sandbox.choose("gone-plugin-box", "python")[1]
              and sandbox.run("python", "print(1)", str(ws), backend="gone-plugin-box").error,
              "a plugin's sandbox chosen in Settings that isn't there now is refused, not swapped for another")
        b.close()
        check(not (b._client and b._client.alive), "its program stops with the code runner")
        b.digest = "0" * 64
        r = sandbox.run("python", "print(1)", str(ws), backend=bid)
        check("files changed since it passed the checks" in r.error,
              "its program isn't started if its files aren't those that passed the probes")
        b.digest = sandbox.files_digest(box_dir)
        check(sandbox.run("python", "print(1)", str(ws), backend=bid).stdout.strip() == "1", "...and is if they are")
        b.close()
    finally:
        for k in [k for k, v in sandbox.BACKENDS.items() if isinstance(v, sandbox.PluginBackend)]:
            sandbox.BACKENDS[k].close()
            del sandbox.BACKENDS[k]
        sandbox.SDK_DIR = ""


sandbox_checks()
backend_checks()
plugin_checks()
plugin_backend_checks()
docker_checks()
apple_checks()
asyncio.run(server_checks())
asyncio.run(lifetime_checks())
wiring_checks()
sys.exit(1 if failures else 0)
