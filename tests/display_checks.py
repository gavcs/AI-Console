#!/usr/bin/env python3
"""Checks on GUI programs in a sandbox box: python/display.py and start_app.

    python3 display_checks.py <project root> <temp dir>

Offline, with stand-ins: a screenshot of a stand-in VNC display (tests/fake_vnc.py) is a PNG of what
it shows; the display job's script starts Xvnc on the box's socket and then the program; a display
job in an Apple container (the stand-in helper, tests/fake_vm.py) gets the socket relayed out to a
folder of yours, and its status names it; other sandboxes say they can't. Prints one "ok"/"FAILED"
line per check; exit code 1 if any failed.
"""
import json
import os
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

ROOT, TMP = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(ROOT / "python"))
import display  # noqa: E402
import sandbox  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print(f"  {'ok' if ok else 'FAILED'}: {what}")
    failures += 0 if ok else 1


TMP.mkdir(parents=True, exist_ok=True)

# ---- a screenshot of a stand-in display ------------------------------------------------------
sock = str(TMP / "vnc.sock")
events = TMP / "events.jsonl"
fake = subprocess.Popen([sys.executable, str(ROOT / "tests" / "fake_vnc.py"), sock, str(events), "64", "40"])
for _ in range(100):
    if os.path.exists(sock):
        break
    time.sleep(0.05)
try:
    png, w, h = display.screenshot(sock)
    ok = png.startswith(b"\x89PNG\r\n\x1a\n") and (w, h) == (64, 40)
    # Decode the PNG (filter 0 rows, as display.png writes them) and look at two pixels.
    idat = b"".join(png[i + 8:i + 8 + struct.unpack(">I", png[i:i + 4])[0]]
                    for i in range(8, len(png) - 12) if png[i + 4:i + 8] == b"IDAT")
    raw = zlib.decompress(idat)
    row = 1 + w * 3

    def px(x, y):
        return tuple(raw[y * row + 1 + x * 3:y * row + 4 + x * 3])
    check(ok and px(10, 5) == (255, 0, 0) and px(10, 35) == (0, 0, 255),
          "a screenshot of the display is a PNG of what it shows")
finally:
    fake.kill()
    fake.wait()
# Xvnc can answer the first request with only a part (the cursor's corner): still the whole screen.
os.environ["FAKE_VNC_PARTIAL"] = "1"
sock2 = str(TMP / "vnc2.sock")
fake = subprocess.Popen([sys.executable, str(ROOT / "tests" / "fake_vnc.py"), sock2, str(events), "64", "40"])
for _ in range(100):
    if os.path.exists(sock2):
        break
    time.sleep(0.05)
try:
    png, w, h = display.screenshot(sock2)
    idat = b"".join(png[i + 8:i + 8 + struct.unpack(">I", png[i:i + 4])[0]]
                    for i in range(8, len(png) - 12) if png[i + 4:i + 8] == b"IDAT")
    raw = zlib.decompress(idat)
    row = 1 + w * 3
    check(tuple(raw[35 * row + 1 + 40 * 3:35 * row + 4 + 40 * 3]) == (0, 0, 255),
          "a display that answers in parts first still gives the whole screen (not black)")
finally:
    fake.kill()
    fake.wait()
    del os.environ["FAKE_VNC_PARTIAL"]
try:
    display.screenshot(str(TMP / "nothing.sock"))
    check(False, "no display: says so")
except display.VNCError as e:
    check("can't reach the display" in str(e), "no display: says so")

# ---- the display job ------------------------------------------------------------------------
script = display.job_script("xclock")
check(f"-rfbunixpath {display.GUEST_SOCKET}" in script and "-SecurityTypes None" in script and
      "-rfbport -1" in script and "export DISPLAY=:1\n" in script and script.rstrip().endswith("\nxclock") and
      script.index("Xvnc :1") < script.index("export DISPLAY") < script.index("\nxclock"),
      "the job starts Xvnc on the box's socket (no TCP, no password), then the program on its display")
check("for wm in openbox fluxbox icewm xfwm4 twm" in script and script.index("for wm in") < script.index("\nxclock"),
      "a window manager starts before the program, when the box has one")
check(display.GUEST_SOCKET.startswith("/var/tmp/") and display.XVNC_PACKAGES["apt"] == ["tigervnc-standalone-server"],
      "the socket is on the box's own file system; where Xvnc comes from is known")

vm = TMP / "vm"
sandbox.VM_HELPER = str(ROOT / "tests" / "fake_vm.py")
sandbox.VM_DIR = str(vm)
os.environ["FAKE_VM_DIR"] = str(TMP / "fake_vm")
(vm).mkdir(exist_ok=True)
k = sandbox.vm_kernel()
(vm / k["file"]).write_bytes(b"kernel")
sandbox._apple_seen = (0.0, "")
ws = TMP / "ws"
jobs = TMP / "jobs"
owner = subprocess.Popen(["/bin/sleep", "60"])
job, why = sandbox.start_job("job-app", "sleep 3", str(ws), str(jobs), backend="apple", display=True, timeout=30,
                             owner_pid=owner.pid)
args = []
for _ in range(100):                          # the job's helper writes its call once it has started
    calls = [json.loads(x) for x in open(TMP / "fake_vm" / "calls.jsonl")] if (TMP / "fake_vm" / "calls.jsonl").exists() else []
    args = next((c for c in calls if c[:1] == ["run"]), [])
    if args:
        break
    time.sleep(0.05)
out = args[args.index("--socket-out") + 1] if "--socket-out" in args else ""
status = json.loads(Path(job.status).read_text()) if job else {}
check(job is not None and out == f"{display.GUEST_SOCKET}:{job.display}" and status.get("display") == job.display and
      len(job.display) < 104 and oct(os.stat(Path(job.display).parent).st_mode & 0o777) == "0o700",
      "a display job relays the box's display out to a socket in a folder only you can open, and its status names it")
check(args[args.index("--owner-pid") + 1] == str(owner.pid) if "--owner-pid" in args else False,
      "a job ends with QwO (its owner), not with the code runner that started it")
check("--stop-file" in args and args[args.index("--stop-file") + 1] == str(jobs / "job-app.stop"),
      "...and the Stop button reaches its helper even with no code runner there")
long, _ = sandbox.start_job("job-long", "sleep 4", str(ws), str(jobs), backend="apple", timeout=30, owner_pid=owner.pid)
adopted = sandbox.adopt_job(str(jobs), "job-long") if long else None
check(adopted is not None and adopted.proc.pid == long.proc.pid and adopted.proc.poll() is None,
      "a code runner that comes later (Codex starts one a message) takes over a job still running")
if long:
    sandbox.stop_job(adopted, "test")
    check(long.proc.wait(timeout=10) is not None, "...and can stop it")
    sandbox.finish_job(long)
owner.kill()
owner.wait()
if job:
    sandbox.finish_job(job)
    check(not Path(job.display).parent.exists() and "display" not in json.loads(Path(job.status).read_text()),
          "...which goes when the job ends")
check(sandbox.adopt_job(str(jobs), "job-app") is None, "...and no code runner takes over a job that has ended")
job, why = sandbox.start_job("job-app2", "sleep 1", str(ws), str(jobs), backend="seatbelt", display=True)
check(job is None and why, "other sandboxes can't run GUI programs, and say so")

print(f"display checks: {failures} failure(s)")
sys.exit(1 if failures else 0)
