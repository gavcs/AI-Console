#!/usr/bin/env python3
"""Builds netfwd for Linux (arm64 and x86-64) in Alpine boxes, with QwO's Apple-container helper.

    python3 vm/netfwd/build.py <build folder>

Needs bin/aiconsole-vm (make bin/aiconsole-vm) and Apple containers set up in QwO (its kernel in the
data folder). See README.md.
"""
import os
import shutil
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
out = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else sys.exit(__doc__)
out.mkdir(parents=True, exist_ok=True)
shutil.copy(Path(__file__).with_name("netfwd.c"), out / "netfwd.c")
os.environ.setdefault("AI_CONSOLE_VM_HELPER", str(REPO / "bin" / "aiconsole-vm"))
os.environ.setdefault("AI_CONSOLE_VM_DIR",
                      os.path.expanduser("~/Library/Application Support/io.github.gavcs.ai-console/vm"))
sys.path.insert(0, str(REPO / "python"))
import sandbox  # noqa: E402

alpine, why = sandbox.find_system("alpine")
if why:
    sys.exit(why)
box = str(out / ".box")
failed = False
for arch, name in (("arm64", "netfwd-linux-arm64"), (sandbox.INTEL, "netfwd-linux-x86_64")):
    r = sandbox.install("apk", ["build-base"], str(out), box, backend="apple", system=alpine, arch=arch)
    if r.exit_code != 0:
        print(f"{arch}: installing build-base failed: {r.error or r.stderr[-500:]}")
        failed = True
        continue
    r = sandbox.run("sh", f"gcc -static -Os -s -Wall -Wextra -o {name} netfwd.c", str(out), timeout=300,
                    backend="apple", system=alpine, arch=arch, box=box)
    print(f"{arch}: {'built ' + name if r.exit_code == 0 else 'failed: ' + (r.error or r.stderr[-800:])}")
    failed |= r.exit_code != 0
sys.exit(1 if failed else 0)
