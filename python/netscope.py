"""A run's network scope, and the proxy on this Mac that holds a sandbox to it.

A scope is a list of entries, each one of:

    github.com            that host, on ports 80 and 443
    *.github.com          github.com and every name under it, on 80 and 443
    github.com:22         that host on port 22 only (ports: one number, or a, b, c)
    10.0.0.0/8            those addresses (and 10.1.2.3 for one), on 80 and 443
    10.0.0.5:8080         that address on that port
    *                     everywhere: no scope (the box gets the whole network, as before)

A sandbox with a scope gets no network of its own, only this proxy: HTTP, and HTTPS (and anything
else) through CONNECT. The proxy resolves names itself, connects only to an address it checked, and
refuses a name that resolves to this Mac, your local network or link-local addresses (the cloud's
metadata service among them) unless an address entry covers it. Every connection, reached or
refused, goes to a ledger (JSON lines), which the run's report sums up.

    proxy = start(Scope.parse(["pypi.org", "*.pythonhosted.org"]), ledger, unix_path=...)
    ... proxy.port (127.0.0.1) / proxy.unix_path ...
    proxy.stop(); summary(ledger)
"""
from __future__ import annotations

import ipaddress
import json
import os
import re
import select
import socket
import socketserver
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

DEFAULT_PORTS = (80, 443)
EVERYWHERE = "*"
MAX_HEAD = 64 * 1024
CONNECT_TIMEOUT = 15.0
IDLE_TIMEOUT = 300.0
_NAME = re.compile(r"^(\*\.)?([a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)(\.[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)*$")


@dataclass(frozen=True)
class Entry:
    name: str = ""                       # a host name ("github.com"), lower-case, no trailing dot
    subdomains: bool = False             # *.name: the name and everything under it
    net: ipaddress.IPv4Network | ipaddress.IPv6Network | None = None
    ports: tuple[int, ...] = DEFAULT_PORTS

    def text(self) -> str:
        what = (f"*.{self.name}" if self.subdomains else self.name) if self.name else (
            str(self.net.network_address) if self.net.num_addresses == 1 else str(self.net))
        if self.net is not None and self.net.version == 6 and self.ports != DEFAULT_PORTS:
            what = f"[{what}]"
        return what if self.ports == DEFAULT_PORTS else f"{what}:{','.join(map(str, self.ports))}"

    def covers_name(self, host: str) -> bool:
        return bool(self.name) and (host == self.name or (self.subdomains and host.endswith("." + self.name)))

    def covers_ip(self, ip) -> bool:
        return self.net is not None and ip.version == self.net.version and ip in self.net


@dataclass(frozen=True)
class Scope:
    entries: tuple[Entry, ...] = ()
    everywhere: bool = False

    @classmethod
    def parse(cls, items) -> "Scope":
        """A scope from a list of entries (see the module's doc). Raises ValueError, naming the
        entry, for one it can't read."""
        if isinstance(items, str):
            items = [items]
        out: list[Entry] = []
        for raw in items or []:
            item = str(raw).strip().lower()
            if not item:
                continue
            if item == EVERYWHERE:
                return cls((), True)
            out.append(_parse_entry(item))
        return cls(tuple(dict.fromkeys(out)), False)

    def texts(self) -> list[str]:
        return [EVERYWHERE] if self.everywhere else [e.text() for e in self.entries]

    def describe(self) -> str:
        return "everywhere" if self.everywhere else ", ".join(self.texts()) or "nowhere"

    def covers(self, other: "Scope") -> bool:
        """Whether everything `other` reaches, this reaches too (for "allowed for this chat")."""
        if self.everywhere:
            return True
        if other.everywhere:
            return False
        return all(any(_entry_within(o, mine) for mine in self.entries) for o in other.entries)

    def check(self, host: str, port: int) -> tuple[list, str]:
        """The addresses `host`:`port` may be reached at, and why not ("" when it may). Resolves
        names; never connects."""
        host = host.strip().lower().rstrip(".")
        if host.startswith("[") and host.endswith("]"):
            host = host[1:-1]
        if not host or not (0 < port < 65536):
            return [], "not a host and port"
        try:
            literal = ipaddress.ip_address(host)
        except ValueError:
            literal = None
        if literal is not None:
            if any(e.covers_ip(literal) and port in e.ports for e in self.entries) or self.everywhere:
                return [literal], ""
            return [], f"{host} is outside this run's network scope"
        named = [e for e in self.entries if e.covers_name(host)]
        if not self.everywhere and not named:
            return [], f"{host} is outside this run's network scope"
        if not self.everywhere and not any(port in e.ports for e in named):
            return [], f"port {port} of {host} is outside this run's network scope"
        try:
            infos = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
        except (socket.gaierror, UnicodeError) as e:
            return [], f"{host} doesn't resolve ({e})"
        ips, private = [], []
        for info in infos:
            ip = ipaddress.ip_address(info[4][0].split("%")[0])
            if ip in ips:
                continue
            if _local(ip) and not any(e.covers_ip(ip) and port in e.ports for e in self.entries):
                private.append(ip)
            else:
                ips.append(ip)
        if not ips and private:
            return [], (f"{host} resolves to {private[0]}, which is this Mac or your local network; "
                        f"name that address in the scope to allow it")
        return ips, "" if ips else f"{host} doesn't resolve"


def _parse_entry(item: str) -> Entry:
    host, ports = item, DEFAULT_PORTS
    if item.startswith("["):                             # [v6] or [v6]:port
        end = item.find("]")
        if end < 0:
            raise ValueError(f"can't read {item!r} as a host, a host:port or an address range")
        host, rest = item[1:end], item[end + 1:]
        if rest:
            if not rest.startswith(":"):
                raise ValueError(f"can't read {item!r} as a host, a host:port or an address range")
            ports = _ports(rest[1:], item)
    elif item.count(":") == 1:
        host, p = item.split(":")
        ports = _ports(p, item)
    try:
        net = ipaddress.ip_network(host, strict=False)
        return Entry(net=net, ports=ports)
    except ValueError:
        pass
    sub = host.startswith("*.")
    if not _NAME.match(host) or len(host) > 253:
        raise ValueError(f"can't read {item!r} as a host, a host:port or an address range")
    return Entry(name=host[2:] if sub else host, subdomains=sub, ports=ports)


def _ports(text: str, item: str) -> tuple[int, ...]:
    try:
        ports = tuple(sorted({int(p) for p in text.split(",") if p.strip()}))
    except ValueError:
        ports = ()
    if not ports or not all(0 < p < 65536 for p in ports):
        raise ValueError(f"the port in {item!r} isn't a number from 1 to 65535")
    return ports


def _entry_within(e: Entry, mine: Entry) -> bool:
    if not set(e.ports) <= set(mine.ports):
        return False
    if e.name:
        return bool(mine.name) and (mine.covers_name(e.name) and (not e.subdomains or mine.subdomains))
    return mine.net is not None and e.net.version == mine.net.version and e.net.subnet_of(mine.net)


def _local(ip) -> bool:
    """This Mac, a local network, link-local (cloud metadata), multicast or reserved addresses."""
    if ip.version == 6 and ip.ipv4_mapped:
        ip = ip.ipv4_mapped
    return (ip.is_loopback or ip.is_private or ip.is_link_local or ip.is_multicast or ip.is_reserved
            or ip.is_unspecified or (ip.version == 4 and ip in ipaddress.ip_network("100.64.0.0/10")))


# ---- the proxy ------------------------------------------------------------------------------

class _Ledger:
    def __init__(self, path: Path | None):
        self.path = path
        self.lock = threading.Lock()

    def write(self, **row) -> None:
        if not self.path:
            return
        row = {"time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), **row}
        with self.lock, open(self.path, "a", encoding="utf-8") as f:
            f.write(json.dumps(row) + "\n")


def _refuse(conn, status: str, why: str) -> None:
    body = f"QwO: {why}.\n".encode()
    head = (f"HTTP/1.1 {status}\r\nContent-Type: text/plain; charset=utf-8\r\n"
            f"Content-Length: {len(body)}\r\nConnection: close\r\nX-QwO-Refused: 1\r\n\r\n").encode()
    try:
        conn.sendall(head + body)
    except OSError:
        pass


def _read_head(conn) -> tuple[bytes, bytes]:
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = conn.recv(8192)
        if not chunk:
            break
        data += chunk
        if len(data) > MAX_HEAD:
            break
    head, _, rest = data.partition(b"\r\n\r\n")
    return head, rest


def _splice(a, b) -> tuple[int, int]:
    """Copies both ways until either side closes or nothing moves for IDLE_TIMEOUT. Returns
    (bytes a→b, bytes b→a)."""
    sent = received = 0
    socks = [a, b]
    while True:
        ready, _, _ = select.select(socks, [], [], IDLE_TIMEOUT)
        if not ready:
            return sent, received
        for s in ready:
            try:
                chunk = s.recv(65536)
            except OSError:
                return sent, received
            if not chunk:
                return sent, received
            other = b if s is a else a
            try:
                other.sendall(chunk)
            except OSError:
                return sent, received
            if s is a:
                sent += len(chunk)
            else:
                received += len(chunk)


class _Handler(socketserver.BaseRequestHandler):
    def handle(self):
        with self.server.counter:
            self.server.active[0] += 1
        try:
            self._handle()
        finally:
            with self.server.counter:
                self.server.active[0] -= 1

    def _handle(self):
        server = self.server
        conn = self.request
        conn.settimeout(CONNECT_TIMEOUT)
        try:
            head, rest = _read_head(conn)
        except OSError:
            return
        lines = head.decode("latin-1").split("\r\n")
        parts = lines[0].split(" ") if lines and lines[0] else []
        if len(parts) != 3:
            _refuse(conn, "400 Bad Request", "this proxy takes HTTP requests and CONNECT")
            return
        method, target, version = parts
        if method.upper() == "CONNECT":
            host, _, port = target.rpartition(":")
            tunnel = True
        else:
            m = re.match(r"^http://(\[[^\]]+\]|[^/:]+)(?::(\d+))?(/.*)?$", target, re.I)
            if not m:
                _refuse(conn, "400 Bad Request", "send a full http:// address, or CONNECT for https")
                return
            host, port, path = m.group(1), m.group(2) or "80", m.group(3) or "/"
            tunnel = False
        try:
            port_n = int(port)
        except ValueError:
            port_n = 0
        ips, why = server.scope.check(host, port_n)
        clean = host.strip("[]").lower()
        if why:
            server.ledger.write(host=clean, port=port_n, allowed=False, why=why)
            _refuse(conn, "403 Forbidden", why)
            return
        upstream, last = None, ""
        for ip in ips:
            try:
                upstream = socket.create_connection((str(ip), port_n), timeout=CONNECT_TIMEOUT)
                break
            except OSError as e:
                last = str(e)
        if upstream is None:
            server.ledger.write(host=clean, port=port_n, ip=str(ips[0]) if ips else "", allowed=True,
                                why=f"couldn't connect: {last}")
            _refuse(conn, "502 Bad Gateway", f"couldn't connect to {clean}:{port_n} ({last})")
            return
        ip = upstream.getpeername()[0]
        conn.settimeout(None)
        upstream.settimeout(None)
        try:
            if tunnel:
                conn.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
                if rest:
                    upstream.sendall(rest)
            else:
                kept = [h for h in lines[1:] if h and not h.lower().startswith(("proxy-", "connection:"))]
                out = "\r\n".join([f"{method} {path} {version}"] + kept + ["Connection: close"]) + "\r\n\r\n"
                upstream.sendall(out.encode("latin-1") + rest)
            sent, received = _splice(conn, upstream)
        except OSError:
            sent = received = 0
        finally:
            upstream.close()
        server.ledger.write(host=clean, port=port_n, ip=ip, allowed=True, sent=sent, received=received)


class _TCP(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = True
    allow_reuse_address = True


class _Unix(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True


@dataclass
class Proxy:
    scope: Scope
    ledger_path: Path | None
    port: int = 0                              # on 127.0.0.1
    unix_path: str = ""
    _servers: list = field(default_factory=list)

    def url(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    def stop(self, wait: float = 3.0) -> None:
        """Stops taking connections, and waits up to `wait` seconds for open ones to end (each is
        in the ledger once it has)."""
        for s in self._servers:
            s.shutdown()
            s.server_close()
        deadline = time.monotonic() + wait
        while self._servers and time.monotonic() < deadline and any(s.active[0] for s in self._servers):
            time.sleep(0.05)
        self._servers.clear()
        if self.unix_path:
            try:
                os.unlink(self.unix_path)
            except OSError:
                pass


def start(scope: Scope, ledger_path: Path | str | None = None, *, unix_path: str = "", tcp: bool = True) -> Proxy:
    """Starts a proxy for `scope`, on 127.0.0.1 (a free port) and/or a Unix socket."""
    proxy = Proxy(scope, Path(ledger_path) if ledger_path else None, unix_path=unix_path)
    ledger = _Ledger(proxy.ledger_path)
    made = []
    if tcp:
        made.append(_TCP(("127.0.0.1", 0), _Handler))
        proxy.port = made[-1].server_address[1]
    if unix_path:
        try:
            os.unlink(unix_path)
        except OSError:
            pass
        made.append(_Unix(unix_path, _Handler))
        os.chmod(unix_path, 0o666)
    for s in made:
        s.scope, s.ledger, s.active, s.counter = scope, ledger, [0], threading.Lock()
        threading.Thread(target=s.serve_forever, kwargs={"poll_interval": 0.2}, daemon=True).start()
    proxy._servers = made
    return proxy


def env(url: str) -> dict:
    """What tells programs in the box to use the proxy (curl, pip, npm, git, requests, apt…)."""
    return {"HTTP_PROXY": url, "HTTPS_PROXY": url, "http_proxy": url, "https_proxy": url,
            "ALL_PROXY": url, "all_proxy": url, "NO_PROXY": "", "no_proxy": "",
            "npm_config_proxy": url, "npm_config_https_proxy": url}


def summary(ledger_path: Path | str | None) -> str:
    """One line for a run's report: "reached pypi.org (3); refused example.com (1)"."""
    if not ledger_path:
        return ""
    reached: dict[str, int] = {}
    refused: dict[str, int] = {}
    try:
        rows = [json.loads(line) for line in Path(ledger_path).read_text(encoding="utf-8").splitlines() if line]
    except (OSError, ValueError):
        return ""
    for r in rows:
        key = f"{r.get('host')}:{r.get('port')}" if r.get("port") not in (80, 443) else str(r.get("host"))
        target = reached if r.get("allowed") and not str(r.get("why", "")).startswith("couldn't") else refused
        target[key] = target.get(key, 0) + 1
    out = []
    if reached:
        out.append("reached " + ", ".join(f"{h} ({n})" for h, n in reached.items()))
    if refused:
        out.append("refused " + ", ".join(f"{h} ({n})" for h, n in refused.items()))
    return "; ".join(out)
