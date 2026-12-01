"""
auth.py - The page's password and login sessions
------------------------------------------------
The page is behind a login: POST /login with the password (TASKS_WEB_PASSWORD) sets a
session cookie, which every page and /api/* request then needs. The board does not use
it: it has its own token (TASKS_BOARD_TOKEN) for /api/board/*.

The session cookie is signed, not stored: <expiry>.<random>.<HMAC-SHA256>. Nothing has to
be kept per session, and sessions survive a restart of the server. The signing key mixes:
  - a random secret kept in $TASKS_DATA_DIR/session.key (created on first start), so
    knowing the password alone does not let anyone forge a cookie, and
  - the password, so changing it logs out every browser.
Deleting session.key (and restarting) also logs everyone out.

The cookie is HttpOnly (scripts cannot read it), SameSite=Strict (other sites cannot
use it) and, over HTTPS, Secure.
"""

import hashlib
import hmac
import logging
import os
import secrets
import time
from http.cookies import CookieError, SimpleCookie
from pathlib import Path

log = logging.getLogger(__name__)

COOKIE_NAME = "rlcd_tasks_session"
KEY_FILE = "session.key"


def _digest(text: str) -> bytes:
    return hashlib.sha256(text.encode("utf-8")).digest()


def _load_secret(data_dir: Path) -> bytes:
    """The random part of the signing key, created on first use (readable by this user only)."""
    path = data_dir / KEY_FILE
    try:
        secret = bytes.fromhex(path.read_text(encoding="ascii").strip())
        if len(secret) >= 32:
            return secret
        log.warning("%s is too short: creating a new one (every browser has to log in again)", path)
    except FileNotFoundError:
        pass
    except (OSError, ValueError) as e:
        log.warning("%s is unreadable (%s): creating a new one (every browser has to log in again)", path, e)
    secret = secrets.token_bytes(32)
    data_dir.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="ascii") as f:
        f.write(secret.hex())
    os.replace(tmp, path)
    return secret


class Sessions:
    """Checks the password and issues / verifies the session cookies.

    With an empty password the page is open (TASKS_ALLOW_NO_WEB_PASSWORD, local tests only).
    """

    def __init__(self, password: str, data_dir: Path, days: int):
        self.enabled = bool(password)
        self._password = _digest(password)
        self._lifetime_s = days * 86400
        self._key = hmac.new(_load_secret(data_dir), b"session\0" + self._password, hashlib.sha256).digest() \
            if self.enabled else b""

    @property
    def lifetime_s(self) -> int:
        return self._lifetime_s

    def password_ok(self, sent: str) -> bool:
        """Constant time (both sides hashed first: the length of the password does not leak either)."""
        return self.enabled and hmac.compare_digest(_digest(sent), self._password)

    def _sign(self, payload: str) -> str:
        return hmac.new(self._key, payload.encode("ascii"), hashlib.sha256).hexdigest()

    def issue(self) -> str:
        payload = f"{int(time.time()) + self._lifetime_s}.{secrets.token_urlsafe(12)}"
        return f"{payload}.{self._sign(payload)}"

    def valid(self, value: str) -> bool:
        if not self.enabled:
            return True
        payload, _, signature = value.rpartition(".")
        if not payload or not hmac.compare_digest(self._sign(payload), signature):
            return False
        try:
            return int(payload.split(".", 1)[0]) > time.time()
        except ValueError:
            return False

    def from_headers(self, cookie_header: str) -> bool:
        """Whether the request's Cookie header carries a valid session."""
        if not self.enabled:
            return True
        try:
            morsel = SimpleCookie(cookie_header or "").get(COOKIE_NAME)
        except CookieError:
            return False
        return morsel is not None and self.valid(morsel.value)

    def set_cookie(self, secure: bool) -> str:
        """Set-Cookie value for a new session."""
        return (f"{COOKIE_NAME}={self.issue()}; Path=/; Max-Age={self._lifetime_s}; HttpOnly; SameSite=Strict"
                + ("; Secure" if secure else ""))

    @staticmethod
    def clear_cookie(secure: bool) -> str:
        return f"{COOKIE_NAME}=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict" + ("; Secure" if secure else "")
