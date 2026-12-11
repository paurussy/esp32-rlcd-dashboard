"""
web.py - The task page, its JSON API and the board's endpoint
-------------------------------------------------------------
    GET    /                  The page (static/index.html); without a session, a redirect to /login
    GET    /login             The login form (static/login.html)
    POST   /login             password=... (form) -> session cookie and back to /, or the form again
    POST   /logout            Ends the session (clears the cookie) -> /login
    GET    /healthz           "ok" (Docker health check, no login)

  For the page (session cookie, see auth.py; 401 without it):
    GET    /ws                WebSocket: the tasks and the boards' status, live (see hub.py).
                              The Origin header is required and must match: CORS does not
                              protect WebSockets, so this is what keeps other sites out.
    GET    /api/tasks         {"tasks": [...], "updated_at", "revision", "board": {see board_status.py}}
    POST   /api/tasks         {"text", "high", "description"?} -> the new task, added at the end.
                              An undo of a delete also sends "position", "created" and "done".
    POST   /api/tasks/order   {"ids": [...]} -> the pending tasks in that order (all of them)
    PATCH  /api/tasks/<id>    Any of text, description, high, done -> the task
                              (the description stays on the server: it is never sent to the board)
    DELETE /api/tasks/<id>    -> the deleted task, with its "position" (for an undo)
    GET    /api/export        Every task, as a JSON file to download (same layout as tasks.json)
    POST   /api/import        {"mode": "replace"|"merge", "data": <an export or a tasks.json>}

  For the board (X-Token header = TASKS_BOARD_TOKEN; X-Board-Id = its MAC, to count boards):
    GET    /api/board/tasks   The pending tasks as text (format in board_format.py), with an
                              ETag. With If-None-Match set to the current ETag: 304, no body.
    GET    /api/board/ws      WebSocket: the same text, sent at once on every change (hub.py)

The page and its API need the session cookie that POST /login sets with the right
password (TASKS_WEB_PASSWORD). Requests that change something must be JSON
(Content-Type: application/json), which a browser only sends cross-site after asking
(CORS preflight, never granted here), and the cookie is SameSite=Strict: another web page
open in the browser cannot change the tasks. The page, the login and /api/* (but
/api/board/*) also only answer to the host names in TASKS_ALLOWED_HOSTS and IP addresses,
against DNS rebinding.

Clients that send a wrong password or token too often are refused for a while (RateLimiter).
"""

import hmac
import ipaddress
import json
import logging
import threading
import time
from html import escape
from http.server import BaseHTTPRequestHandler
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from .auth import Sessions
from . import hub as live
from .board_status import BoardStatus
from .hub import Hub
from .settings import Settings
from .store import InvalidTask, TaskStore
from .websocket import WebSocket, handshake_error

log = logging.getLogger(__name__)

STATIC_DIR = Path(__file__).resolve().parent / "static"
PAGE_PATH = STATIC_DIR / "index.html"
LOGIN_PATH = STATIC_DIR / "login.html"
MAX_LOGIN_BYTES = 2048
CSP = ("default-src 'self'; style-src 'self' 'unsafe-inline'; script-src 'self' 'unsafe-inline'; "
       "img-src 'self' data:; form-action 'self'; frame-ancestors 'none'; base-uri 'none'")
MAX_REQUEST_BYTES = 8192  # A 2000 character description in multibyte text fits
MAX_IMPORT_BYTES = 2_000_000


class RateLimiter:
    """Refuses a client (by IP) for `window_s` after `max_failures` wrong tokens within `window_s`.

    In memory: a restart forgets it, which is fine for slowing down token guessing.
    """

    def __init__(self, max_failures: int = 10, window_s: int = 60):
        self._max = max_failures
        self._window = window_s
        self._lock = threading.Lock()
        self._failures: dict[str, list[float]] = {}

    def _recent(self, client: str, now: float) -> list[float]:
        times = [t for t in self._failures.get(client, []) if now - t < self._window]
        if times:
            self._failures[client] = times
        else:
            self._failures.pop(client, None)
        return times

    def blocked(self, client: str) -> bool:
        with self._lock:
            return len(self._recent(client, time.monotonic())) >= self._max

    def failed(self, client: str) -> None:
        with self._lock:
            now = time.monotonic()
            self._recent(client, now)
            self._failures.setdefault(client, []).append(now)
            if len(self._failures) > 10_000:  # Bounded memory: drop the oldest clients
                for key in list(self._failures)[:5_000]:
                    del self._failures[key]


def tokens_match(sent: str, expected: str) -> bool:
    return bool(expected) and hmac.compare_digest(sent.encode(), expected.encode())


class Handler(BaseHTTPRequestHandler):
    # Set by cli.main() before serving
    store: TaskStore
    status: BoardStatus
    hub: Hub
    settings: Settings
    sessions: Sessions
    limiter: RateLimiter = RateLimiter()

    server_version = "RLCDTasks"
    sys_version = ""  # Do not advertise the Python version

    def log_message(self, fmt, *args):
        log.debug("%s %s", self._client_ip(), fmt % args)

    # ----- helpers -----
    def _client_ip(self) -> str:
        """The real client IP: behind Cloudflare (TASKS_TRUST_PROXY) every request comes from the tunnel."""
        if self.settings.trust_proxy:
            forwarded = (self.headers.get("CF-Connecting-IP")
                         or self.headers.get("X-Forwarded-For", "").split(",")[0]).strip()
            if forwarded:
                return forwarded
        return self.client_address[0]

    def _send(self, code: int, body: bytes, content_type: str, extra_headers: dict | None = None) -> None:
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        for name, value in (extra_headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def _json(self, code: int, payload, extra_headers: dict | None = None) -> None:
        self._send(code, json.dumps(payload, ensure_ascii=False).encode("utf-8"),
                   "application/json; charset=utf-8", extra_headers)

    def _error(self, code: int, message: str) -> None:
        self._json(code, {"error": message})

    def _refuse_token(self, what: str) -> None:
        client = self._client_ip()
        self.limiter.failed(client)
        log.warning("Wrong %s from %s", what, client)
        self._error(401, "bad token")

    def _rate_limited(self) -> bool:
        if not self.limiter.blocked(self._client_ip()):
            return False
        self._send(429, b'{"error": "too many wrong tokens, wait a minute"}', "application/json",
                   {"Retry-After": "60"})
        return True

    @staticmethod
    def _hostname(value: str) -> str:
        return (urlsplit(f"//{value}").hostname or "").lower()

    def _host_allowed(self, host: str) -> bool:
        if not host:
            return True  # HTTP/1.0 clients (curl -0); browsers always send it
        name = self._hostname(host)
        try:
            ipaddress.ip_address(name)
            return True
        except ValueError:
            return name in self.settings.allowed_hosts

    def _same_site(self) -> bool:
        """Known host name and, when the browser says where the request comes from, the same origin.
        False after answering with the error."""
        host = self.headers.get("Host", "")
        if not self._host_allowed(host):
            log.warning("Refused request for host %r (add it to TASKS_ALLOWED_HOSTS if it is yours)", host)
            self._error(403, "unknown host name: add it to TASKS_ALLOWED_HOSTS")
            return False
        origin = self.headers.get("Origin")
        if origin and origin != "null" and urlsplit(origin).netloc.lower() != host.lower():
            self._error(403, "cross-site request")
            return False
        return True

    def _logged_in(self) -> bool:
        return self.sessions.from_headers(self.headers.get("Cookie", ""))

    def _https(self) -> bool:
        """Whether the browser talks HTTPS to us: behind Cloudflare the server itself only sees HTTP."""
        if not self.settings.trust_proxy:
            return False
        proto = self.headers.get("X-Forwarded-Proto", "").split(",")[0].strip().lower()
        return proto == "https" or '"scheme":"https"' in self.headers.get("CF-Visitor", "").replace(" ", "")

    def _api_allowed(self) -> bool:
        """For the page's API: known host and same origin, then the session."""
        if not self._same_site():
            return False
        if self._logged_in():
            return True
        self._error(401, "not logged in")
        return False

    def _redirect(self, location: str, cookie: str = "") -> None:
        self.send_response(303)
        self.send_header("Location", location)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", "0")
        if cookie:
            self.send_header("Set-Cookie", cookie)
        self.end_headers()

    def _login_page(self, code: int = 200, error: str = "") -> None:
        try:
            page = LOGIN_PATH.read_text(encoding="utf-8").replace("{{error}}", escape(error))
        except OSError:
            self._error(500, f"{LOGIN_PATH.name} is missing")
            return
        self._send(code, page.encode("utf-8"), "text/html; charset=utf-8", {"Content-Security-Policy": CSP})

    def _login(self) -> None:
        """POST /login: the form's password -> a session cookie, or the form again with the error."""
        if self._rate_limited() or not self._same_site():
            return
        if not self.sessions.enabled:
            self._redirect("/")
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = -1
        if not 0 < length <= MAX_LOGIN_BYTES or self.headers.get_content_type() != "application/x-www-form-urlencoded":
            self._login_page(400, "Send the form on this page.")
            return
        fields = parse_qs(self.rfile.read(length).decode("utf-8", errors="replace"), max_num_fields=4)
        if self.sessions.password_ok(fields.get("password", [""])[0]):
            log.info("Login from %s", self._client_ip())
            self._redirect("/", self.sessions.set_cookie(self._https()))
            return
        client = self._client_ip()
        self.limiter.failed(client)
        log.warning("Wrong password from %s", client)
        self._login_page(401, "Wrong password.")

    def _logout(self) -> None:
        if not self._same_site():
            return
        self._redirect("/login", self.sessions.clear_cookie(self._https()))

    def _body(self, limit: int = MAX_REQUEST_BYTES) -> dict | None:
        """The JSON object of the request, or None after answering with the error."""
        if self.headers.get_content_type() != "application/json":
            self._error(415, "body must be application/json")
            return None
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = -1
        if not 0 < length <= limit:
            self._error(413 if length > 0 else 400, "bad body size")
            return None
        try:
            data = json.loads(self.rfile.read(length).decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            self._error(400, "body is not JSON")
            return None
        if not isinstance(data, dict):
            self._error(400, "body must be an object")
            return None
        return data

    def _task_id(self) -> int | None:
        """The id in /api/tasks/<id>, or None (not found) after answering."""
        tail = self._path().removeprefix("/api/tasks/")
        if self._path() == tail or not tail.isdigit():
            self._error(404, "not found")
            return None
        return int(tail)

    def _path(self) -> str:
        return urlsplit(self.path).path

    def _answer(self, action) -> None:
        try:
            result = action()
        except InvalidTask as e:
            self._error(400, str(e))
            return
        if result is None or result is False:
            self._error(404, "no such task")
        else:
            self._json(200, result if result is not True else {"ok": True})

    # ----- the board -----
    def _board_allowed(self) -> bool:
        """The board's token (rate limited). False after answering with the error."""
        if self._rate_limited():
            return False
        if not tokens_match(self.headers.get("X-Token", ""), self.settings.board_token):
            self._refuse_token("board token")
            return False
        return True

    def _board_id(self) -> str:
        return BoardStatus.board_id(self.headers.get("X-Board-Id", ""), self._client_ip(),
                                    self.headers.get("User-Agent", ""))

    def _board_tasks(self) -> None:
        """The tasks for the board: 200 with the body and its ETag, or 304 when it already holds them."""
        if not self._board_allowed():
            return
        body, key = self.store.board_body()
        etag = f'"{key}"'
        client = self.headers.get("User-Agent", "")
        sent = [tag.strip().removeprefix("W/") for tag in self.headers.get("If-None-Match", "").split(",")]
        self.status.seen(self._board_id(), key, client)
        self.hub.board_changed()
        if etag in sent:
            self.send_response(304)
            self.send_header("ETag", etag)
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        log.info("Board %s downloaded the tasks (%s)", self._client_ip(), key)
        self._send(200, body.encode("utf-8"), "text/plain; charset=utf-8", {"ETag": etag})

    # ----- WebSockets (hub.py) -----
    def _websocket(self) -> WebSocket | None:
        """Accepts the upgrade, or answers 400 / 426 and returns None."""
        problem = handshake_error(self.headers)
        if problem:
            extra = {"Sec-WebSocket-Version": "13"} if "version" in problem else None
            self._send(426 if extra else 400, json.dumps({"error": problem}).encode(), "application/json", extra)
            return None
        return WebSocket.upgrade(self, live.MAX_MESSAGE, live.IDLE_TIMEOUT_S, self._client_ip())

    def _board_ws(self) -> None:
        if not self._board_allowed() or (ws := self._websocket()) is None:
            return
        self.hub.serve_board(ws, self._board_id(), self.headers.get("User-Agent", ""))

    def _page_ws(self) -> None:
        # Browsers always send Origin on a WebSocket; without it the request is not from the page
        if not self.headers.get("Origin"):
            self._error(403, "Origin required")
            return
        if not self._api_allowed() or (ws := self._websocket()) is None:
            return
        cookie = self.headers.get("Cookie", "")
        self.hub.serve_page(ws, lambda: self.sessions.from_headers(cookie))

    # ----- routes -----
    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        path = self._path()
        if path in ("/", "/index.html"):
            if not self._same_site():
                return
            if not self._logged_in():
                self._redirect("/login")
                return
            try:
                self._send(200, PAGE_PATH.read_bytes(), "text/html; charset=utf-8", {"Content-Security-Policy": CSP})
            except OSError:
                self._error(500, f"{PAGE_PATH.name} is missing")
        elif path == "/login":
            if not self._same_site():
                return
            if self._logged_in():
                self._redirect("/")
            else:
                self._login_page()
        elif path == "/healthz":
            self._send(200, b"ok\n", "text/plain")
        elif path == "/api/board/tasks":
            self._board_tasks()
        elif path == "/api/board/ws":
            self._board_ws()
        elif path == "/ws":
            self._page_ws()
        elif path == "/api/tasks":
            if self._api_allowed():
                self._json(200, self.hub.page_state())
        elif path == "/api/export":
            if self._api_allowed():
                name = time.strftime("tasks-%Y-%m-%d.json")
                self._json(200, self.store.export(), {"Content-Disposition": f'attachment; filename="{name}"'})
        else:
            self._error(404, "not found")

    def do_POST(self):
        routes = {"/api/tasks": MAX_REQUEST_BYTES, "/api/tasks/order": MAX_REQUEST_BYTES,
                  "/api/import": MAX_IMPORT_BYTES}
        path = self._path()
        if path == "/login":
            self._login()
        elif path == "/logout":
            self._logout()
        elif path not in routes:
            self._error(404, "not found")
        elif self._api_allowed() and (fields := self._body(routes[path])) is not None:
            if path == "/api/tasks":
                self._answer(lambda: self.store.add(fields))
            elif path == "/api/tasks/order":
                self._answer(lambda: self.store.reorder(fields.get("ids")))
            else:
                self._answer(lambda: self.store.import_tasks(fields.get("data"), fields.get("mode")))

    def do_PATCH(self):
        if not self._api_allowed() or (task_id := self._task_id()) is None:
            return
        if (fields := self._body()) is not None:
            self._answer(lambda: self.store.update(task_id, fields))

    def do_DELETE(self):
        if self._api_allowed() and (task_id := self._task_id()) is not None:
            self._answer(lambda: self.store.delete(task_id))
