"""
settings.py - The server's settings, from environment variables
---------------------------------------------------------------
Every setting comes from the environment (in Docker: the .env file next to compose.yaml).
See .env.example and the table in server/README.md.

    TASKS_BOARD_TOKEN            Required. Same value as TASKS_TOKEN in the board's secrets.h.
    TASKS_WEB_PASSWORD           Required. Password of the page's login (12+ characters).
    TASKS_SESSION_DAYS           How long a login lasts (default 30 days).
    TASKS_ALLOW_NO_WEB_PASSWORD  1 = start without a password: no login (local tests only).
    TASKS_ALLOWED_HOSTS       Host names the page is opened with, comma separated.
    TASKS_BIND / TASKS_PORT   Where to listen (default 0.0.0.0:8765).
    TASKS_DATA_DIR            Where tasks.json lives (default /data, the Docker volume).
    TASKS_TRUST_PROXY         1 = take the client IP from CF-Connecting-IP / X-Forwarded-For.
    TASKS_BOARD_SEEN_MIN      The page warns when the board has not asked for this long.
    TASKS_LOG_LEVEL           DEBUG, INFO (default), WARNING...
"""

import os
from dataclasses import dataclass
from pathlib import Path

TRUE = ("1", "true", "yes", "on")
MIN_PASSWORD_LENGTH = 12


class SettingsError(ValueError):
    """A setting is missing or invalid: the message says which and how to fix it."""


def _env(name: str, default: str = "") -> str:
    return os.environ.get(name, default).strip()


def _flag(name: str) -> bool:
    return _env(name).lower() in TRUE


def _int(name: str, default: int, low: int, high: int) -> int:
    raw = _env(name, str(default))
    try:
        value = int(raw)
    except ValueError:
        raise SettingsError(f"{name} must be a number, not {raw!r}") from None
    if not low <= value <= high:
        raise SettingsError(f"{name} must be between {low} and {high}, not {value}")
    return value


@dataclass(frozen=True)
class Settings:
    board_token: str
    web_password: str
    session_days: int
    allowed_hosts: frozenset[str]
    bind: str
    port: int
    data_dir: Path
    trust_proxy: bool
    board_seen_min: int
    log_level: str

    @classmethod
    def from_env(cls) -> "Settings":
        board_token = _env("TASKS_BOARD_TOKEN")
        if not board_token:
            raise SettingsError("TASKS_BOARD_TOKEN is not set: give it the value of TASKS_TOKEN in the "
                                "board's secrets.h")
        if _env("TASKS_WEB_TOKEN") and not _env("TASKS_WEB_PASSWORD"):
            raise SettingsError("TASKS_WEB_TOKEN was renamed TASKS_WEB_PASSWORD: rename it in .env")
        web_password = os.environ.get("TASKS_WEB_PASSWORD", "")  # Not stripped: spaces may be part of it
        if not web_password and not _flag("TASKS_ALLOW_NO_WEB_PASSWORD"):
            raise SettingsError("TASKS_WEB_PASSWORD is not set: without it anyone who finds the page can edit "
                                "the tasks. Set TASKS_ALLOW_NO_WEB_PASSWORD=1 to run without it (local tests only)")
        if web_password and len(web_password) < MIN_PASSWORD_LENGTH:
            raise SettingsError(f"TASKS_WEB_PASSWORD is too short: use at least {MIN_PASSWORD_LENGTH} characters "
                                "(the page is on the internet)")
        if web_password and web_password == board_token:
            raise SettingsError("TASKS_WEB_PASSWORD and TASKS_BOARD_TOKEN must be different")
        hosts = {"localhost", "127.0.0.1"} | {h.strip().lower() for h in _env("TASKS_ALLOWED_HOSTS").split(",")
                                              if h.strip()}
        level = _env("TASKS_LOG_LEVEL", "INFO").upper()
        if level not in ("DEBUG", "INFO", "WARNING", "ERROR"):
            raise SettingsError(f"TASKS_LOG_LEVEL must be DEBUG, INFO, WARNING or ERROR, not {level!r}")
        return cls(board_token=board_token,
                   web_password=web_password,
                   session_days=_int("TASKS_SESSION_DAYS", 30, 1, 365),
                   allowed_hosts=frozenset(hosts),
                   bind=_env("TASKS_BIND", "0.0.0.0"),
                   port=_int("TASKS_PORT", 8765, 1, 65535),
                   data_dir=Path(_env("TASKS_DATA_DIR", "/data")),
                   trust_proxy=_flag("TASKS_TRUST_PROXY"),
                   board_seen_min=_int("TASKS_BOARD_SEEN_MIN", 20, 2, 24 * 60),
                   log_level=level)
