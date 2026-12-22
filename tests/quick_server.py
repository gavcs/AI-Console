#!/usr/bin/env python3
"""HTTP servers for the tests that start listening at once.

    python3 quick_server.py <port>      # answers 200 to every GET on 127.0.0.1:<port>

Python's HTTPServer looks up the machine's name when it binds
(socket.getfqdn), and on GitHub's macOS runners that lookup takes about 35 s,
during which the port does not accept connections. QuickServer skips it; the
tests' fake servers (fake_model.py, the runtime download server) use it too.
"""
from __future__ import annotations

import socketserver
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class QuickServer(ThreadingHTTPServer):
    def server_bind(self) -> None:
        socketserver.TCPServer.server_bind(self)           # no name lookup
        host, port = self.server_address[:2]
        self.server_name, self.server_port = host, port


class _Ok(BaseHTTPRequestHandler):
    def do_GET(self) -> None:
        body = b"ok\n"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args) -> None:
        pass


if __name__ == "__main__":
    print(f"Serving HTTP on 127.0.0.1 port {sys.argv[1]}", flush=True)
    QuickServer(("127.0.0.1", int(sys.argv[1])), _Ok).serve_forever()
