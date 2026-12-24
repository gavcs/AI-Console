#!/usr/bin/env python3
"""A background job (start_job) in a plugin's sandbox: starts the plugin's program, asks it for
the run (backend/run, with the job's time limit) and writes the output it sends as it comes
(backend/output) to stdout, which is the job's output file. The run's end goes to the status
file python/sandbox.py's finish_job() reads ({"exit_code", "timed_out", "error"}).

    plugin_job.py <job>.plugin.json     (written by sandbox.PluginBackend.job_command)
"""
import json
import os
import sys


def main() -> int:
    with open(sys.argv[1], encoding="utf-8") as f:
        job = json.load(f)
    if job.get("sdk"):
        sys.path.insert(0, job["sdk"])
    from aiconsole_plugin.client import ProgramClient

    params = job["params"]
    status: dict = {}
    if job.get("digest"):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import sandbox                       # (next to this file) the same digest the app computes
        if sandbox.files_digest(job["plugin_dir"]) != job["digest"]:
            status = {"exit_code": 1, "error": "the plugin's files changed since it passed the checks"}
            sys.stdout.write(status["error"] + "\n")
            with open(job["status"], "w", encoding="utf-8") as f:
                json.dump(status, f)
            return 1

    def output(method: str, p: dict) -> None:
        if method == "backend/output" and p.get("run") in (None, params["run"]):
            stream = sys.stdout if p.get("stream") != "stderr" else sys.stderr
            stream.write(str(p.get("text", "")))
            stream.flush()

    client = None
    try:
        client = ProgramClient(job["plugin_dir"], data_dir=job["data_dir"], sdk_path=job.get("sdk") or None,
                               on_notification=output)
        client.initialize(permissions=[], settings={}, kinds={"sandbox-backend": [1]}, events=[])
        r = client.backend_run(params)
        sys.stdout.write(str(r.get("stdout") or ""))
        sys.stdout.write(str(r.get("stderr") or ""))
        sys.stdout.flush()
        status = {"exit_code": r.get("exit_code") if isinstance(r.get("exit_code"), int) else 1}
        if r.get("stopped"):
            status["timed_out"] = "time" in str(r["stopped"])
            status["error"] = str(r["stopped"])
        if r.get("error"):
            status["error"] = str(r["error"])
    except Exception as e:  # noqa: BLE001 - whatever went wrong, the job says so
        status = {"exit_code": 1, "error": f"the plugin's sandbox couldn't run it: {e}"}
        sys.stdout.write(status["error"] + "\n")
    finally:
        if client is not None:
            client.close()
        tmp = job["status"] + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(status, f)
        os.replace(tmp, job["status"])
    return int(status.get("exit_code") or 0)


if __name__ == "__main__":
    sys.exit(main())
