"""
tasks_server - Task list web page for the ESP32 RLCD dashboard
--------------------------------------------------------------
Serves a small web page, behind a password login, where you manage your pending
tasks, and keeps them in $TASKS_DATA_DIR/tasks.json. The board keeps a WebSocket open
(GET /api/board/ws) and gets every change at once, or downloads them (GET /api/board/tasks)
once per WiFi window with its power saving on. The board always opens the connection:
the server never connects to the board, so it can run anywhere the board can reach (a Docker host behind a
Cloudflare Tunnel, or a PC on the same network).

Settings come from environment variables (see settings.py and .env.example).

Usage:
    python -m tasks_server            # From the server/ folder
    docker compose up -d              # See server/README.md
"""

import argparse
import logging
import signal
import sys
from http.server import ThreadingHTTPServer

from .auth import Sessions
from .board_status import BoardStatus
from .hub import Hub
from .settings import Settings, SettingsError
from .store import TaskStore
from .web import Handler

log = logging.getLogger("tasks_server")


def _stop(signum, frame):
    raise KeyboardInterrupt  # docker stop sends SIGTERM: leave serve_forever() cleanly


def main() -> None:
    parser = argparse.ArgumentParser(prog="tasks_server", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--debug", action="store_true", help="log every request (same as TASKS_LOG_LEVEL=DEBUG)")
    args = parser.parse_args()

    try:
        settings = Settings.from_env()
    except SettingsError as e:
        sys.exit(f"tasks_server: {e}")

    # Logs go to stdout: Docker (docker compose logs) or the console keeps them
    logging.basicConfig(level=logging.DEBUG if args.debug else settings.log_level,
                        format="%(asctime)s %(levelname)s %(name)s: %(message)s", stream=sys.stdout)

    try:
        store = TaskStore(settings.data_dir / "tasks.json")
    except OSError as e:
        sys.exit(f"tasks_server: cannot read {settings.data_dir}: {e}")
    Handler.store = store
    Handler.status = BoardStatus(settings.board_seen_min)
    Handler.hub = Hub(store, Handler.status)
    store.on_change = Handler.hub.tasks_changed  # Every change reaches the open pages and boards at once
    Handler.settings = settings
    try:
        Handler.sessions = Sessions(settings.web_password, settings.data_dir, settings.session_days)
    except OSError as e:
        sys.exit(f"tasks_server: cannot create the session key in {settings.data_dir}: {e}")

    try:
        server = ThreadingHTTPServer((settings.bind, settings.port), Handler)
    except OSError as e:
        sys.exit(f"tasks_server: cannot listen on {settings.bind}:{settings.port}: {e}")
    server.daemon_threads = True
    log.info("Task page on port %d, data in %s (%d tasks), allowed hosts: %s", settings.port,
             settings.data_dir, len(store.all()), ", ".join(sorted(settings.allowed_hosts)))
    if not settings.web_password:
        log.warning("No TASKS_WEB_PASSWORD: no login, anyone who reaches the page can edit the tasks")

    signal.signal(signal.SIGTERM, _stop)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        log.info("Stopped")
