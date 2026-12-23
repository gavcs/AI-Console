#!/usr/bin/env python3
"""Check a plugin's sandbox before the app offers it (Settings → Sandbox → Check): the probes of
docs/plugin-protocol.md section 7, run through the plugin's own program as the code runner would
start it. Prints {"ok", "results": [{"name", "ok", "detail"}], "error"} as JSON.

    backend_check.py --plugin <folder> --backend <id> --data <its storage> [--sdk <sdk/python>]
"""
import argparse
import json
import os
import sys


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plugin", required=True)
    ap.add_argument("--backend", required=True)
    ap.add_argument("--data", required=True)
    ap.add_argument("--sdk", default=os.environ.get("PYTHONPATH", "").split(os.pathsep)[0])
    a = ap.parse_args()
    a.sdk = os.path.abspath(a.sdk) if a.sdk else ""
    if a.sdk and a.sdk not in sys.path:
        sys.path.insert(0, a.sdk)
    try:
        from aiconsole_plugin import probes
        report = probes.probe_plugin(a.plugin, a.backend, data_dir=a.data, sdk_path=a.sdk or None)
        out = {"ok": report.ok, "results": report.to_json()["probes"]}
    except Exception as e:  # noqa: BLE001 - the check failed to run: say so, as a result
        out = {"ok": False, "results": [], "error": f"the check couldn't run: {e}"}
    print(json.dumps(out))
    return 0 if out["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
