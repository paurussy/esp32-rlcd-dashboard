"""
websocket.py - A minimal WebSocket (RFC 6455) on top of http.server
-------------------------------------------------------------------
Just what the page and the board need: text messages, ping / pong and close. The
server never fragments what it sends, and refuses fragmented or binary messages from
the clients (neither sends them). Python standard library only, like the rest.

Each connection lives in the thread of its HTTP request (ThreadingHTTPServer): the
thread reads, and anyone may send (the hub's broadcasts, the pings): sending is locked.
A read that sees nothing for `idle_timeout_s` ends the connection. The hub pings every
connection more often than that, and every client answers pings, so this only happens
when the other side is gone without closing (WiFi lost, laptop asleep).
"""

import base64
import hashlib
import logging
import socket
import struct
import threading

log = logging.getLogger(__name__)

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"  # Fixed by RFC 6455

OP_CONTINUATION, OP_TEXT, OP_BINARY = 0x0, 0x1, 0x2
OP_CLOSE, OP_PING, OP_PONG = 0x8, 0x9, 0xA

CLOSE_NORMAL = 1000
CLOSE_GOING_AWAY = 1001
CLOSE_PROTOCOL_ERROR = 1002
CLOSE_UNSUPPORTED = 1003
CLOSE_BAD_DATA = 1007
CLOSE_TOO_BIG = 1009
CLOSE_TRY_AGAIN = 1013  # Too many connections
CLOSE_NOT_LOGGED_IN = 4401  # Ours: the page goes to the login


class Closed(Exception):
    """The connection is over (closed by either side, or broken)."""


def accept_key(key: str) -> str:
    return base64.b64encode(hashlib.sha1((key + GUID).encode("ascii")).digest()).decode("ascii")


def handshake_error(headers) -> str:
    """Why the request is not a valid WebSocket opening handshake, or "" when it is."""
    if "websocket" not in headers.get("Upgrade", "").lower():
        return "expected a WebSocket upgrade"
    if "upgrade" not in headers.get("Connection", "").lower():
        return "expected Connection: Upgrade"
    if headers.get("Sec-WebSocket-Version", "").strip() != "13":
        return "only WebSocket version 13 is supported"
    try:
        if len(base64.b64decode(headers.get("Sec-WebSocket-Key", "").strip(), validate=True)) != 16:
            raise ValueError
    except ValueError:
        return "bad Sec-WebSocket-Key"
    return ""


class WebSocket:
    """One accepted connection. Build it with `upgrade()`."""

    def __init__(self, sock: socket.socket, rfile, wfile, peer: str, max_message: int, idle_timeout_s: float):
        self._sock = sock
        self._rfile = rfile
        self._wfile = wfile
        self._max = max_message
        self._send_lock = threading.Lock()
        self._closed = False
        self.peer = peer
        sock.settimeout(idle_timeout_s)

    @classmethod
    def upgrade(cls, handler, max_message: int, idle_timeout_s: float, peer: str) -> "WebSocket":
        """Answers the opening handshake of `handler` (already checked with handshake_error()).

        The status line is written by hand: http.server answers as HTTP/1.0, and a
        WebSocket upgrade must be HTTP/1.1.
        """
        key = handler.headers.get("Sec-WebSocket-Key", "").strip()
        handler.close_connection = True  # After this the socket is no longer HTTP
        handler.wfile.write(("HTTP/1.1 101 Switching Protocols\r\n"
                             "Upgrade: websocket\r\n"
                             "Connection: Upgrade\r\n"
                             f"Sec-WebSocket-Accept: {accept_key(key)}\r\n"
                             "\r\n").encode("ascii"))
        handler.wfile.flush()
        return cls(handler.connection, handler.rfile, handler.wfile, peer, max_message, idle_timeout_s)

    @property
    def closed(self) -> bool:
        return self._closed

    # ----- sending (any thread) -----
    def _send(self, opcode: int, payload: bytes) -> None:
        length = len(payload)
        if length < 126:
            header = struct.pack("!BB", 0x80 | opcode, length)
        elif length < 1 << 16:
            header = struct.pack("!BBH", 0x80 | opcode, 126, length)
        else:
            header = struct.pack("!BBQ", 0x80 | opcode, 127, length)
        with self._send_lock:
            if self._closed:
                raise Closed()
            try:
                self._wfile.write(header + payload)
                self._wfile.flush()
            except OSError as e:
                self._closed = True
                raise Closed() from e

    def send_text(self, text: str) -> None:
        self._send(OP_TEXT, text.encode("utf-8"))

    def ping(self) -> None:
        self._send(OP_PING, b"")

    def close(self, code: int = CLOSE_NORMAL, reason: str = "") -> None:
        """Sends the close frame (once) and shuts the socket: the reading thread ends."""
        if self._closed:
            return
        try:
            self._send(OP_CLOSE, struct.pack("!H", code) + reason.encode("utf-8")[:120])
        except Closed:
            pass
        self._closed = True
        try:
            self._sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    # ----- receiving (the connection's own thread) -----
    def _read(self, n: int) -> bytes:
        try:
            data = self._rfile.read(n) if n else b""
        except (OSError, ValueError) as e:  # Timeout, reset, or the file closed by close()
            self._closed = True
            raise Closed() from e
        if len(data) != n:
            self._closed = True
            raise Closed()
        return data

    def _fail(self, code: int, reason: str) -> None:
        log.info("WebSocket %s: %s", self.peer, reason)
        self.close(code, reason)
        raise Closed()

    def receive(self) -> str:
        """The next text message. Answers pings on the way; raises Closed when the connection ends."""
        while True:
            first, second = self._read(2)
            fin, opcode = first & 0x80, first & 0x0F
            masked, length = second & 0x80, second & 0x7F
            if first & 0x70 or not masked:
                self._fail(CLOSE_PROTOCOL_ERROR, "bad frame (reserved bits or not masked)")
            if length == 126:
                length = struct.unpack("!H", self._read(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read(8))[0]
            if opcode >= 0x8 and (length > 125 or not fin):
                self._fail(CLOSE_PROTOCOL_ERROR, "bad control frame")
            if length > self._max:
                self._fail(CLOSE_TOO_BIG, "message too large")
            mask = self._read(4)
            data = bytes(b ^ mask[i & 3] for i, b in enumerate(self._read(length)))

            if opcode == OP_CLOSE:
                self.close(CLOSE_NORMAL)
                raise Closed()
            if opcode == OP_PING:
                self._send(OP_PONG, data)
                continue
            if opcode == OP_PONG:
                continue
            if opcode != OP_TEXT or not fin:
                self._fail(CLOSE_UNSUPPORTED, "only unfragmented text messages are accepted")
            try:
                return data.decode("utf-8")
            except UnicodeDecodeError:
                self._fail(CLOSE_BAD_DATA, "text is not UTF-8")
