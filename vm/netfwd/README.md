# netfwd

The way out of a sandbox box whose network has a scope (see `python/netscope.py` and the README's
"Network scope"). The box has no network; QwO relays its proxy into the box as a Unix socket, and
`netfwd` listens on 127.0.0.1:3128, passes each connection to that socket, and runs the program.

    netfwd PORT SOCKET -- PROGRAM [ARGS...]

The built programs are in `python/netfwd/` (so they ship with the app's Python files): static,
stripped Linux binaries for arm64 (what QwO's VMs run, Intel boxes included) and x86-64 (for Docker
on Intel Macs, later).

## Building them

`build.py` builds both in Alpine Linux boxes with QwO's own Apple-container helper (macOS 26 on Apple
silicon, Apple containers set up in QwO). It installs `build-base` in a throwaway box, compiles
`netfwd.c` with `gcc -static -Os -s`, and writes the two programs next to `netfwd.c` in the build folder:

    python3 vm/netfwd/build.py <build folder>
    cp <build folder>/netfwd-linux-* python/netfwd/

Built on 2026-12-24 with Alpine 3 (gcc, musl):

    614046fb7331031ba59f2e4317743e0d1662f1696e84497b9335c466c543ff0d  netfwd-linux-arm64
    39941bd80daeb5aefc76dcc12310663e49506f9018b397a580cead2f3c7ef8b0  netfwd-linux-x86_64
