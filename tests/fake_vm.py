#!/usr/bin/env python3
"""A stand-in for the aiconsole-vm helper (vm/), for tests.

Point the code runner at it with AI_CONSOLE_VM_HELPER=/path/to/fake_vm.py. It
appends each command line to $FAKE_VM_DIR/calls.jsonl.

  check            "ok" ($FAKE_VM_UNSUPPORTED: "needs macOS 26 or later", exit 1)
  rosetta          "installed" ($FAKE_VM_NO_ROSETTA: "not installed")
  fetch-kernel     writes 2 MB to --out after "downloading" ($FAKE_VM_404: fails as a
                   release without the file would)
  run ... -- CMD   (an install, "sh -c '... install ...'", is only noted in the --layer
                   file, made empty if missing; $FAKE_VM_INSTALL_FAILS: it fails)
                   runs CMD on this machine instead of in a VM, in --workspace (paths
                   under --workdir mean that folder), with the --env variables; stops it at --timeout; writes --status.
                   $FAKE_VM_OOM: "killed for memory" (exit 137); $FAKE_VM_NO_PROGRAM: the image
                   lacks the program.
"""
import json
import os
import subprocess
import sys
import time

STATE = os.environ.get("FAKE_VM_DIR", "/tmp/fake-vm")
os.makedirs(STATE, exist_ok=True)
args = sys.argv[1:]
with open(os.path.join(STATE, "calls.jsonl"), "a", encoding="utf-8") as f:
    f.write(json.dumps(args) + "\n")


def opt(name, default=""):
    return args[args.index(name) + 1] if name in args else default


if args[:1] == ["check"]:
    if os.environ.get("FAKE_VM_UNSUPPORTED"):
        print("needs macOS 26 or later")
        sys.exit(1)
    print("ok")
    sys.exit(0)

if args[:1] == ["rosetta"]:                    # $FAKE_VM_NO_ROSETTA: not installed on this Mac
    print("not installed" if os.environ.get("FAKE_VM_NO_ROSETTA") else "installed")
    sys.exit(0)

if args[:1] == ["fetch-kernel"]:
    for n in (1, 2):
        sys.stderr.write(f"aiconsole-vm: downloaded {n} of 2 MB\n")
        sys.stderr.flush()
        time.sleep(0.2)
    if os.environ.get("FAKE_VM_404"):
        sys.stderr.write("aiconsole-vm: could not get the kernel: the server answered 404\n")
        sys.exit(125)
    os.makedirs(os.path.dirname(opt("--out")), exist_ok=True)
    with open(opt("--out"), "wb") as f:
        f.write(b"\0" * 2_000_000)
    print("ok 2000000")
    sys.exit(0)

if args[:1] == ["run"]:
    cmd = args[args.index("--") + 1:]
    if cmd[:1] and cmd[0].endswith("/netfwd-linux-arm64") and cmd[3:4] == ["--"]:
        cmd = cmd[4:]                          # netfwd is a Linux program: the run goes on without it here
    env = {"PATH": os.environ.get("PATH", "")}
    for i, a in enumerate(args):
        if a == "--env":
            k, _, v = args[i + 1].partition("=")
            env[k] = v
    status = opt("--status")
    store = opt("--root")
    image = opt("--image")
    seen = os.path.join(STATE, "images.json")
    images = json.load(open(seen)) if os.path.exists(seen) else []
    if image not in images:
        sys.stderr.write(f"aiconsole-vm: fetching {image} (first run)\n")
        json.dump(images + [image], open(seen, "w"))
    sys.stderr.write("aiconsole-vm: starting\n")
    sys.stderr.flush()
    done = {"boot_seconds": 0.01, "timed_out": False}
    layer = opt("--layer")
    if layer and not os.path.exists(layer):    # a box's layer, made empty the first time
        os.makedirs(os.path.dirname(layer), exist_ok=True)
        open(layer, "w").close()
    installing = cmd[:2] == ["sh", "-c"] and any(w in cmd[2] for w in ("apt-get install", "pip install", "npm install", "apk add", "dnf install", "zypper", "pacman -S"))
    if os.environ.get("FAKE_VM_OOM"):
        done["exit_code"] = 137
    elif os.environ.get("FAKE_VM_NO_PROGRAM"):           # as the helper says when the image lacks it
        done["error"] = f'internalError: "failed to find target executable {cmd[0]}"'
        done["exit_code"] = 125
    elif installing:                           # nothing to install on this Mac: note it in the layer
        if os.environ.get("FAKE_VM_INSTALL_FAILS"):
            sys.stderr.write("E: Unable to locate package\n")
            done["exit_code"] = 100
        else:
            with open(layer, "a") as f:
                f.write(cmd[2] + "\n")
            print("installed")
            done["exit_code"] = 0
    else:
        if cmd and cmd[0] == "python3":
            cmd[0] = sys.executable
        guest, ws = opt("--workdir"), opt("--workspace") or opt("--workdir")

        def host(p):                   # a path in the VM, on this machine
            return ws + p[len(guest):] if p == guest or p.startswith(guest + "/") else p
        cmd = [host(a) for a in cmd]
        env = {k: host(v) for k, v in env.items()}
        proc = subprocess.Popen(cmd, cwd=ws, env=env)
        try:
            done["exit_code"] = proc.wait(timeout=float(opt("--timeout", "60")))
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            done["exit_code"], done["timed_out"] = 137, True
    done["seconds"] = 0.05
    if status:
        json.dump(done, open(status, "w"))
    del store
    sys.exit(done["exit_code"])

sys.stderr.write(f"fake aiconsole-vm: unknown command {args}\n")
sys.exit(2)
