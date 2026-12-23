"""JSON-RPC 2.0, one object per line (docs/plugin-protocol.md section 3).

`Connection` is both sides' transport: the plugin's (`Plugin`, on its own stdin
and stdout) and the app's (`ProgramClient`, on the program's pipes). It reads
messages on one thread, answers each request on a thread of its own (so a slow
handler never holds up the others), delivers notifications in order on one
more thread, and serializes everything it writes.
"""
from __future__ import annotations

import itertools
import json
import sys
import threading
import traceback
from collections.abc import Callable
from dataclasses import dataclass
from queue import SimpleQueue
from typing import Any, BinaryIO

from . import spec


class RpcError(Exception):
    """A JSON-RPC error: raised by a handler to answer with it, or received as an answer."""

    def __init__(self, code: int, message: str, data: Any = None):
        super().__init__(f"{message} ({code})")
        self.code = code
        self.message = message
        self.data = data

    def to_json(self) -> dict:
        error = {"code": self.code, "message": self.message}
        if self.data is not None:
            error["data"] = self.data
        return error


class AppError(RpcError):
    """The app answered a plugin's request with an error (`code`, `message`, `data`)."""


class PluginError(RpcError):
    """A plugin's program answered the app's request with an error."""


class CallTimeout(TimeoutError):
    """No answer came within the request's time limit."""


class Disconnected(ConnectionError):
    """The other side is gone (its program ended, or the pipe closed)."""


Json = Any


@dataclass
class Reply:
    """A request handler's result with something to do once it has been sent (`then`)."""
    result: Json
    then: Callable[[], None]


RequestHandler = Callable[[str, Json], Json]
NotificationHandler = Callable[[str, Json], None]


def _valid_id(value: Any) -> bool:
    return isinstance(value, (str, int)) and not isinstance(value, bool)


def encode(message: dict) -> bytes:
    """A message as one line of UTF-8 JSON (ValueError if it can't be JSON)."""
    return json.dumps(message, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode("utf-8") + b"\n"


class _Pending:
    """A request waiting for its answer."""

    __slots__ = ("done", "result", "error")

    def __init__(self) -> None:
        self.done = threading.Event()
        self.result: Json = None
        self.error: BaseException | None = None


class Connection:
    """One side of a JSON-RPC connection over a pair of byte streams.

    on_request(method, params) returns a result (or a Reply) or raises RpcError; anything
    else it raises is answered as an internal error. on_notification(method, params) gets
    notifications, one at a time, in the order they came, on a thread of their own.
    `note_now(method, params)`, if given, is called on the reading thread as each
    notification is read, before anything after it is: for state that requests read next
    (it must be quick and must not block). on_junk(line, why) is told of lines that aren't
    messages. `answer_invalid`: answer a line that isn't a request with an error (the
    plugin's side does; the app's side logs it and ignores it). `fatal_overlong`: a line
    longer than the limit ends the connection (the app's side) rather than being skipped.
    `remote_error`: the RpcError subclass raised for an error answer. `end_reason()` says why
    the connection ended when the stream does (Disconnected's message).
    """

    def __init__(self, reader: BinaryIO, writer: BinaryIO, *,
                 on_request: RequestHandler,
                 on_notification: NotificationHandler,
                 on_junk: Callable[[bytes, str], None] | None = None,
                 answer_invalid: bool = True,
                 fatal_overlong: bool = False,
                 remote_error: type[RpcError] = RpcError,
                 end_reason: Callable[[], str] | None = None,
                 note_now: NotificationHandler | None = None,
                 max_workers: int = 32,
                 max_line: int = spec.MAX_LINE):
        self._reader = reader
        self._writer = writer
        self._on_request = on_request
        self._on_notification = on_notification
        self._on_junk = on_junk or (lambda line, why: None)
        self._answer_invalid = answer_invalid
        self._fatal_overlong = fatal_overlong
        self._remote_error = remote_error
        self._max_line = max_line
        self._end_reason = end_reason or (lambda: "the other side closed the connection")
        self._note_now = note_now
        self._workers = threading.BoundedSemaphore(max_workers)
        self._write_lock = threading.Lock()
        self._pending: dict[int, _Pending] = {}
        self._pending_lock = threading.Lock()
        self._ids = itertools.count(1)
        self._notes: SimpleQueue = SimpleQueue()
        self._closed = threading.Event()
        self.close_reason = ""
        threading.Thread(target=self._deliver_notifications, name="rpc-notifications", daemon=True).start()

    # ---- state ----------------------------------------------------------------------------------

    @property
    def closed(self) -> bool:
        return self._closed.is_set()

    def close(self, reason: str) -> None:
        """Stop: every request still waiting fails with Disconnected(reason)."""
        with self._pending_lock:
            if self._closed.is_set():
                return
            self.close_reason = reason
            self._closed.set()
            pending, self._pending = self._pending, {}
        self._notes.put(None)
        for p in pending.values():
            p.error = Disconnected(reason)
            p.done.set()

    # ---- sending --------------------------------------------------------------------------------

    def _write(self, data: bytes) -> None:
        if self._closed.is_set():
            raise Disconnected(self.close_reason or "the connection is closed")
        try:
            with self._write_lock:
                self._writer.write(data)
                self._writer.flush()
        except (OSError, ValueError) as e:           # a broken pipe, or a stream already closed
            self.close(f"could not write: {e}")
            raise Disconnected(self.close_reason) from e

    def _message(self, message: dict) -> bytes:
        try:
            data = encode(message)
        except (TypeError, ValueError) as e:
            raise RpcError(spec.INVALID_PARAMS, f"the message can't be sent as JSON: {e}") from e
        if len(data) - 1 > self._max_line:
            raise RpcError(spec.TOO_LARGE, f"the message is {len(data) - 1} bytes; a line is at most {self._max_line}")
        return data

    def notify(self, method: str, params: Json = None) -> None:
        """Send a notification (no answer)."""
        message = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            message["params"] = params
        self._write(self._message(message))

    def request(self, method: str, params: Json = None, timeout: float | None = spec.REQUEST_TIMEOUT) -> Json:
        """Send a request and wait for its answer. Raises `remote_error` for an error answer,
        CallTimeout if none comes in `timeout` seconds (None: wait as long as it takes), and
        Disconnected if the other side goes away first."""
        request_id = next(self._ids)
        message = {"jsonrpc": "2.0", "id": request_id, "method": method}
        if params is not None:
            message["params"] = params
        data = self._message(message)
        pending = _Pending()
        with self._pending_lock:
            if self._closed.is_set():
                raise Disconnected(self.close_reason or "the connection is closed")
            self._pending[request_id] = pending
        try:
            self._write(data)
            if not pending.done.wait(timeout):
                raise CallTimeout(f"{method}: no answer in {timeout:g} s")
        finally:
            with self._pending_lock:
                self._pending.pop(request_id, None)
        if pending.error is not None:
            raise pending.error
        return pending.result

    def _respond(self, request_id: Any, *, result: Json = None, error: RpcError | None = None) -> None:
        if error is not None:
            message = {"jsonrpc": "2.0", "id": request_id, "error": error.to_json()}
        else:
            message = {"jsonrpc": "2.0", "id": request_id, "result": result}
        try:
            data = self._message(message)
        except RpcError as e:                        # the result itself can't be sent: say why
            data = self._message({"jsonrpc": "2.0", "id": request_id, "error": e.to_json()})
        try:
            self._write(data)
        except Disconnected:
            pass                                     # nobody is left to answer

    # ---- receiving ------------------------------------------------------------------------------

    def serve(self) -> str:
        """Read and handle messages until the stream ends or a protocol error ends it. Returns
        why it stopped."""
        reason = ""
        try:
            while not self._closed.is_set():
                line = self._reader.readline(self._max_line + 1)
                if not line:
                    break
                if len(line) > self._max_line and not line.endswith(b"\n"):
                    self._skip_rest_of_line()
                    why = f"a line longer than {self._max_line} bytes"
                    self._on_junk(line[:200], why)
                    if self._fatal_overlong:
                        reason = f"protocol error: {why}"
                        break
                    if self._answer_invalid:
                        self._respond(None, error=RpcError(spec.INVALID_REQUEST, f"{why} was skipped"))
                    continue
                if line.strip():
                    self._handle_line(line)
        except (OSError, ValueError) as e:
            reason = f"could not read: {e}"
        self.close(reason or self._end_reason())
        return self.close_reason

    def serve_in_background(self, on_end: Callable[[str], None] | None = None) -> threading.Thread:
        """serve() on a thread of its own; on_end(reason) is called when it stops."""
        def run() -> None:
            reason = self.serve()
            if on_end:
                on_end(reason)
        thread = threading.Thread(target=run, name="rpc-reader", daemon=True)
        thread.start()
        return thread

    def _skip_rest_of_line(self) -> None:
        while True:
            chunk = self._reader.readline(1 << 20)
            if not chunk or chunk.endswith(b"\n"):
                return

    def _invalid(self, line: bytes, code: int, why: str, request_id: Any = None) -> None:
        self._on_junk(line[:200], why)
        if self._answer_invalid:
            self._respond(request_id if _valid_id(request_id) else None, error=RpcError(code, why))

    def _handle_line(self, line: bytes) -> None:
        try:
            message = json.loads(line)
        except (UnicodeDecodeError, json.JSONDecodeError) as e:
            self._invalid(line, spec.PARSE_ERROR, f"not JSON: {e}")
            return
        if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
            self._invalid(line, spec.INVALID_REQUEST, "not a JSON-RPC 2.0 message (one object per line)",
                          message.get("id") if isinstance(message, dict) else None)
            return
        method = message.get("method")
        if method is None and ("result" in message or "error" in message):
            self._handle_response(line, message)
            return
        if not isinstance(method, str) or not method:
            self._invalid(line, spec.INVALID_REQUEST, "a request needs a method", message.get("id"))
            return
        params = message.get("params")
        if params is not None and not isinstance(params, (dict, list)):
            self._invalid(line, spec.INVALID_REQUEST, "params must be an object or an array", message.get("id"))
            return
        if "id" not in message:
            if self._note_now is not None:
                try:
                    self._note_now(method, params)
                except Exception:                    # a bug there mustn't stop the reading
                    traceback.print_exc(file=sys.stderr)
            self._notes.put((method, params))
            return
        request_id = message["id"]
        if not _valid_id(request_id):
            self._invalid(line, spec.INVALID_REQUEST, "a request's id is a number or a string")
            return
        threading.Thread(target=self._answer, args=(request_id, method, params),
                         name=f"rpc-{method}", daemon=True).start()

    def _handle_response(self, line: bytes, message: dict) -> None:
        request_id = message.get("id")
        with self._pending_lock:
            pending = self._pending.get(request_id) if _valid_id(request_id) else None
        if pending is None:
            self._on_junk(line[:200], f"an answer to no request waiting (id {request_id!r})")
            return
        if "error" in message:
            error = message["error"] if isinstance(message["error"], dict) else {}
            code = error.get("code")
            pending.error = self._remote_error(code if isinstance(code, int) else spec.INTERNAL_ERROR,
                                               str(error.get("message", "error")), error.get("data"))
        else:
            pending.result = message.get("result")
        pending.done.set()

    def _answer(self, request_id: Any, method: str, params: Json) -> None:
        with self._workers:
            try:
                result = self._on_request(method, params)
            except RpcError as e:
                self._respond(request_id, error=e)
            except Exception as e:                   # a bug in a handler: say so, and keep going
                traceback.print_exc(file=sys.stderr)
                self._respond(request_id, error=RpcError(spec.INTERNAL_ERROR, f"{type(e).__name__}: {e}"))
            else:
                if isinstance(result, Reply):
                    self._respond(request_id, result=result.result)
                    result.then()
                else:
                    self._respond(request_id, result=result)

    def _deliver_notifications(self) -> None:
        while True:
            item = self._notes.get()
            if item is None:
                return
            method, params = item
            try:
                self._on_notification(method, params)
            except Exception:                        # a bug in a handler: logged, and the rest still come
                traceback.print_exc(file=sys.stderr)
