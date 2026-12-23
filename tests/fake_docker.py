#!/usr/bin/env python3
"""A stand-in for the `docker` CLI, for tests of python/sandbox.py.

Point the code runner at it with AI_CONSOLE_DOCKER=/path/to/fake_docker.py.
It keeps its state in $FAKE_DOCKER_DIR (images pulled, containers) and
appends each command line to calls.jsonl there.

  info                  the daemon's version, or an error if $FAKE_DOCKER_DOWN is set
  image inspect IMAGE   found only once pulled
  pull IMAGE            "pulls" it
  run ... IMAGE CMD...  runs CMD on this machine instead of in a container: in
                        the -w folder, with the -e variables, stdin passed on.
                        $FAKE_DOCKER_OOM: it is "killed for memory" (exit 137).
                        An install ("sh -c '... install ...'") only "succeeds".
  commit NAME TAG       TAG becomes an image (image inspect finds it)
  inspect -f ... NAME   "<OOMKilled> <exit code>"
  kill NAME / rm -f NAME
"""
import json
import os
import signal
import subprocess
import sys

STATE = os.environ.get("FAKE_DOCKER_DIR", "/tmp/fake-docker")
os.makedirs(STATE, exist_ok=True)
args = sys.argv[1:]
with open(os.path.join(STATE, "calls.jsonl"), "a", encoding="utf-8") as f:
    f.write(json.dumps(args) + "\n")


def load(name, default):
    try:
        with open(os.path.join(STATE, name), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def save(name, value):
    with open(os.path.join(STATE, name), "w", encoding="utf-8") as f:
        json.dump(value, f)


if args[:1] == ["info"]:
    if os.environ.get("FAKE_DOCKER_DOWN"):
        sys.stderr.write("failed to connect to the docker API: is the docker daemon running?\n")
        sys.exit(1)
    print("29.0.0")
    sys.exit(0)

if args[:2] == ["image", "inspect"]:
    sys.exit(0 if args[2] in load("images.json", []) else 1)

if args[:1] == ["pull"]:
    save("images.json", load("images.json", []) + [args[1]])
    print(f"pulled {args[1]}")
    sys.exit(0)

if args[:1] == ["run"]:
    # docker run [options] IMAGE CMD...: options taking a value, then the image.
    takes_value = {"--name", "--network", "--tmpfs", "--user", "--cap-drop", "--security-opt", "--pids-limit",
                   "--memory", "--memory-swap", "--cpus", "--ulimit", "-v", "-w", "-e"}
    i, name, cwd, env, mounts = 1, "", None, {"PATH": os.environ.get("PATH", "")}, {}
    while i < len(args) and args[i].startswith("-"):
        opt = args[i]
        value = args[i + 1] if opt in takes_value else None
        if opt == "--name":
            name = value
        elif opt == "-w":
            cwd = value
        elif opt == "-v":
            host, _, guest = value.partition(":")
            mounts[guest] = host
        elif opt == "-e":
            k, _, v = value.partition("=")
            env[k] = v
        i += 2 if opt in takes_value else 1
    image, cmd = args[i], args[i + 1:]

    def host(p):                       # a path in the container, on this machine
        for guest, h in mounts.items():
            if p == guest or p.startswith(guest + "/"):
                return h + p[len(guest):]
        return p
    cwd = host(cwd) if cwd else cwd
    cmd = [host(a) for a in cmd]
    env = {k: host(v) for k, v in env.items()}
    containers = load("containers.json", {})
    if os.environ.get("FAKE_DOCKER_OOM"):
        containers[name] = {"oom": True, "code": 137}
        save("containers.json", containers)
        sys.exit(137)
    if cmd[:3] == ["timeout", "-s", "KILL"]:
        cmd = cmd[4:]
    if cmd[:2] == ["sh", "-c"] and any(w in cmd[2] for w in ("apt-get install", "pip install", "npm install", "apk add", "dnf install", "zypper", "pacman -S")):
        containers[name] = {"oom": False, "code": 0, "image": image, "installed": cmd[2]}
        save("containers.json", containers)
        print("installed")
        sys.exit(0)
    if cmd and cmd[0] == "python3":
        cmd[0] = sys.executable
    proc = subprocess.Popen(cmd, cwd=cwd, env=env)
    containers[name] = {"pid": proc.pid, "oom": False, "code": None, "image": image}
    save("containers.json", containers)
    code = proc.wait()
    containers = load("containers.json", {})
    containers[name]["code"] = 137 if code < 0 else code
    save("containers.json", containers)
    sys.exit(137 if code < 0 else code)

if args[:1] == ["commit"]:                     # docker commit CONTAINER TAG: TAG is an image now
    save("images.json", load("images.json", []) + [args[2]])
    sys.exit(0)

if args[:1] == ["inspect"]:
    c = load("containers.json", {}).get(args[-1], {})
    print(f"{'true' if c.get('oom') else 'false'} {c.get('code', 0)}")
    sys.exit(0)

if args[:1] == ["kill"]:
    c = load("containers.json", {}).get(args[-1], {})
    if c.get("pid"):
        try:
            os.kill(c["pid"], signal.SIGKILL)
        except OSError:
            pass
    sys.exit(0)

if args[:1] == ["rm"]:
    containers = load("containers.json", {})
    containers.pop(args[-1], None)
    save("containers.json", containers)
    sys.exit(0)

sys.stderr.write(f"fake docker: unknown command {args}\n")
sys.exit(2)
