#!/usr/bin/env python3
"""Checks on a run's network scope and its proxy: python/netscope.py.

    python3 netscope_checks.py <project root> <temp dir>

Offline: a stand-in web server on 127.0.0.1 is the only thing reached. Reading scopes (hosts,
*.subdomains, ports, address ranges, everywhere, bad entries), what one scope covers of another, and
the proxy: CONNECT and plain HTTP to a host in scope go through; a host out of scope, a port out of
scope, and a name that resolves to this Mac are refused with a 403 and logged; the Unix socket
works the same; the ledger sums up. Prints one "ok"/"FAILED" line per check; exit code 1 if any
failed.
"""
import http.server
import json
import os
import socket
import sys
import threading
from pathlib import Path

ROOT, TMP = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(ROOT / "python"))
import netscope  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print(f"  {'ok' if ok else 'FAILED'}: {what}")
    failures += 0 if ok else 1


TMP.mkdir(parents=True, exist_ok=True)

# ---- scopes ---------------------------------------------------------------------------------
S = netscope.Scope.parse
s = S(["GitHub.com", "*.pythonhosted.org", "10.0.0.0/8", "example.com:22", "[::1]:8080", " ", "github.com"])
check(s.texts() == ["github.com", "*.pythonhosted.org", "10.0.0.0/8", "example.com:22", "[::1]:8080"],
      "a scope reads hosts, *.subdomains, ports, ranges and IPv6; case and repeats don't matter")
check(S(["pypi.org", "*"]).everywhere and S(["*"]).describe() == "everywhere" and S([]).describe() == "nowhere",
      "* means everywhere")
bad = []
for item in ["bad host!", "a.com:0", "a.com:http", "[::1", "-a.com"]:
    try:
        S([item])
    except ValueError as e:
        bad.append(str(e))
check(len(bad) == 5 and all("can't read" in b or "isn't a number" in b for b in bad), "bad entries are refused, by name")
check(s.check("api.github.com", 443)[1].endswith("outside this run's network scope") and
      s.check("github.com", 443)[1] == "" and s.check("files.pythonhosted.org", 443)[1] == "" and
      s.check("pythonhosted.org", 80)[1] == "", "a name is that host; *.name is it and everything under it")
check("port 443" in s.check("example.com", 443)[1] and "port 8080" in s.check("github.com", 8080)[1],
      "only the ports named (80 and 443 when none are)")
check(s.check("10.1.2.3", 443)[1] == "" and "outside" in s.check("11.0.0.1", 443)[1], "address ranges")
check(s.covers(S(["files.pythonhosted.org", "10.2.0.0/16"])) and not s.covers(S(["gitlab.com"])) and
      not s.covers(S(["github.com:22"])) and not s.covers(S(["*"])) and S(["*"]).covers(s),
      "what one scope covers of another (for \"allowed for this chat\")")
local = S(["localhost:8080"]).check("localhost", 8080)[1]
check("this Mac or your local network" in local, "a name that resolves to this Mac is refused unless its address is named")
check(S(["127.0.0.1:8080"]).check("127.0.0.1", 8080)[1] == "", "...and allowed when it is")

# ---- the proxy ------------------------------------------------------------------------------


class Hello(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = f"hello {self.path} {self.headers.get('Host')}".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


web = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Hello)
threading.Thread(target=web.serve_forever, daemon=True).start()
WEB = web.server_address[1]

ledger = TMP / "ledger.jsonl"
sock_path = str(TMP / "proxy.sock")
proxy = netscope.start(S([f"127.0.0.1:{WEB}", "localhost:9"]), ledger, unix_path=sock_path)


def ask(raw: bytes, unix=False) -> bytes:
    c = socket.socket(socket.AF_UNIX) if unix else socket.socket()
    c.settimeout(10)
    c.connect(sock_path if unix else ("127.0.0.1", proxy.port))
    c.sendall(raw)
    out = b""
    while True:
        try:
            chunk = c.recv(65536)
        except socket.timeout:
            break
        if not chunk:
            break
        out += chunk
        if raw.startswith(b"CONNECT") and out.startswith(b"HTTP/1.1 200") and b"hello" in out:
            break
    c.close()
    return out


def tunnel(unix=False) -> bytes:
    req = (f"CONNECT 127.0.0.1:{WEB} HTTP/1.1\r\nHost: 127.0.0.1:{WEB}\r\n\r\n"
           f"GET /through HTTP/1.1\r\nHost: inside\r\nConnection: close\r\n\r\n").encode()
    return ask(req, unix)


out = tunnel()
check(out.startswith(b"HTTP/1.1 200 Connection established") and b"hello /through inside" in out,
      "CONNECT to a host in scope goes through")
out = ask(f"GET http://127.0.0.1:{WEB}/plain HTTP/1.1\r\nHost: 127.0.0.1:{WEB}\r\nProxy-Connection: keep-alive\r\n\r\n".encode())
check(b"200" in out.split(b"\r\n")[0] and b"hello /plain 127.0.0.1" in out, "plain HTTP to a host in scope goes through")
out = ask(b"CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\n")
check(out.startswith(b"HTTP/1.1 403") and b"example.com is outside" in out and b"X-QwO-Refused" in out,
      "a host out of scope is refused with a 403 that says why")
out = ask(f"CONNECT 127.0.0.1:{WEB + 1 if WEB < 65535 else WEB - 1} HTTP/1.1\r\n\r\n".encode())
check(out.startswith(b"HTTP/1.1 403"), "a port out of scope is refused")
out = ask(b"CONNECT localhost:9 HTTP/1.1\r\n\r\n")
check(out.startswith(b"HTTP/1.1 403") and b"this Mac or your local network" in out,
      "a name in scope that resolves to this Mac is refused")
out = ask(b"GET /no-host HTTP/1.1\r\n\r\n")
check(out.startswith(b"HTTP/1.1 400"), "a request that isn't for a proxy is refused")
out = tunnel(unix=True)
check(out.startswith(b"HTTP/1.1 200") and b"hello /through" in out and oct(os.stat(sock_path).st_mode & 0o777) == "0o666",
      "the Unix socket works the same")
proxy.stop()
check(not os.path.exists(sock_path), "stopping removes its socket")
rows = [json.loads(line) for line in ledger.read_text().splitlines()]
reached = [r for r in rows if r["allowed"]]
refused = [r for r in rows if not r["allowed"]]
check(len(reached) == 3 and len(refused) == 3 and all(r.get("ip") == "127.0.0.1" for r in reached) and
      all(r.get("why") for r in refused), "every connection is in the ledger, reached or refused, with why")
summ = netscope.summary(ledger)
check(summ.startswith(f"reached 127.0.0.1:{WEB} (3)") and "refused example.com (1)" in summ and
      "localhost:9 (1)" in summ, "the ledger sums up for the run's report")
env = netscope.env("http://127.0.0.1:3128")
check(env["HTTPS_PROXY"] == env["https_proxy"] == "http://127.0.0.1:3128" and env["NO_PROXY"] == "",
      "the box is told to use it (and to send nothing around it)")
web.shutdown()

print(f"netscope checks: {failures} failure(s)")
sys.exit(1 if failures else 0)
