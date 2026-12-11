"""
hub.py - Live updates over WebSocket, for the pages and the boards
------------------------------------------------------------------
    GET /ws               The page (session cookie). The server sends JSON:
                            {"type": "tasks", "tasks", "updated_at", "revision", "board"}
                                on connecting and after every change of the tasks
                            {"type": "board", "board"}
                                when a board connects, leaves, or reports the list it holds
                          The page sends nothing: its changes go through the JSON API.
                          Closed with 4401 when the session expires.

    GET /api/board/ws     The board (X-Token, X-Board-Id). Text messages:
                            board -> "hash <hash>"   right after connecting: the list it holds
                            server -> "ok"           it holds the current one
                            server -> <body>         a new list (the GET /api/board/tasks body)
                            board -> "got <hash>"    after each list received
                          Every change of what the board shows is sent at once.

Each connection is served by the thread of its request (it reads until the connection
ends). The hub's own thread does the broadcasts and the pings, so a change made through
the API never waits for a slow client. Pings go every PING_S: Cloudflare closes a
WebSocket after 100 s without traffic, and a client that stops answering is dropped
after IDLE_TIMEOUT_S.
"""

import json
import logging
import queue
import threading
import time

from .board_status import BoardStatus
from .store import TaskStore
from .websocket import CLOSE_GOING_AWAY, CLOSE_NOT_LOGGED_IN, CLOSE_TRY_AGAIN, Closed, WebSocket

log = logging.getLogger(__name__)

PING_S = 25
IDLE_TIMEOUT_S = 75   # Three missed pings
MAX_PAGES = 50        # Each connection holds a thread
MAX_BOARDS = 10
MAX_MESSAGE = 4096    # What a client may send (the board's messages are ~25 bytes)


class _Page:
    def __init__(self, ws: WebSocket, still_logged_in):
        self.ws = ws
        self.still_logged_in = still_logged_in  # () -> bool, checked at every ping


class _Board:
    def __init__(self, ws: WebSocket, board_id: str, client: str):
        self.ws = ws
        self.board_id = board_id
        self.client = client
        self.sent = ""  # Hash of the last list sent to it (or that it said it holds)
        self.lock = threading.Lock()


class Hub:
    def __init__(self, store: TaskStore, status: BoardStatus):
        self._store = store
        self._status = status
        self._lock = threading.Lock()
        self._pages: set[_Page] = set()
        self._boards: set[_Board] = set()
        self._events: queue.Queue[str] = queue.Queue()
        self._thread = threading.Thread(target=self._run, name="ws-hub", daemon=True)
        self._thread.start()

    # ----- what is sent -----
    def page_state(self) -> dict:
        """What GET /api/tasks answers, and the "tasks" message."""
        tasks, revision = self._store.snapshot()
        _, key = self._store.board_body()
        return {"tasks": tasks, "updated_at": self._store.updated_at, "revision": revision,
                "board": self._status.snapshot(key)}

    def board_state(self) -> dict:
        _, key = self._store.board_body()
        return self._status.snapshot(key)

    def counts(self) -> tuple[int, int]:
        with self._lock:
            return len(self._pages), len(self._boards)

    # ----- events (any thread) -----
    def tasks_changed(self) -> None:
        self._events.put("tasks")

    def board_changed(self) -> None:
        self._events.put("board")

    # ----- connections (each in its request's thread, until it ends) -----
    def serve_page(self, ws: WebSocket, still_logged_in) -> None:
        page = _Page(ws, still_logged_in)
        with self._lock:
            full = len(self._pages) >= MAX_PAGES
            if not full:
                self._pages.add(page)
        if full:
            log.warning("Too many pages connected (%d): refusing %s", MAX_PAGES, ws.peer)
            ws.close(CLOSE_TRY_AGAIN, "too many connections")
            return
        log.debug("Page %s connected", ws.peer)
        try:
            ws.send_text(json.dumps({"type": "tasks", **self.page_state()}, ensure_ascii=False))
            while True:
                ws.receive()  # The page sends nothing: this waits for the end (and answers pings)
        except Closed:
            pass
        finally:
            with self._lock:
                self._pages.discard(page)
            ws.close(CLOSE_GOING_AWAY)
            log.debug("Page %s left", ws.peer)

    def serve_board(self, ws: WebSocket, board_id: str, client: str) -> None:
        board = _Board(ws, board_id, client)
        with self._lock:
            full = len(self._boards) >= MAX_BOARDS
            if not full:
                self._boards.add(board)
        if full:
            log.warning("Too many boards connected (%d): refusing %s", MAX_BOARDS, ws.peer)
            ws.close(CLOSE_TRY_AGAIN, "too many connections")
            return
        self._status.connected(board_id, client)
        log.info("Board %s (%s) connected live", board_id, ws.peer)
        self.board_changed()
        try:
            while True:
                command, _, value = ws.receive().strip().partition(" ")
                if command not in ("hash", "got"):
                    log.debug("Board %s sent an unknown message %r", board_id, command[:20])
                    continue
                self._status.seen(board_id, value, client)
                with board.lock:
                    board.sent = value
                if command == "hash":  # Its first message: send the list unless it holds it
                    if not self._send_list(board):
                        ws.send_text("ok")
                self.board_changed()
        except Closed:
            pass
        finally:
            with self._lock:
                self._boards.discard(board)
            ws.close(CLOSE_GOING_AWAY)
            self._status.disconnected(board_id)
            log.info("Board %s (%s) disconnected", board_id, ws.peer)
            self.board_changed()

    def _send_list(self, board: _Board) -> bool:
        """Sends the current list unless the board was already sent it (or holds it). True if sent."""
        body, key = self._store.board_body()
        with board.lock:
            if board.sent == key:
                return False
            board.sent = key
        try:
            board.ws.send_text(body)
        except Closed:
            return False
        log.info("Board %s sent the tasks live (%s)", board.board_id, key)
        return True

    # ----- the hub's thread -----
    def _run(self) -> None:
        next_ping = time.monotonic() + PING_S
        while True:
            events = set()
            try:
                events.add(self._events.get(timeout=max(0.0, next_ping - time.monotonic())))
                while True:  # Several changes in a row (an import, a clear): one broadcast
                    events.add(self._events.get_nowait())
            except queue.Empty:
                pass
            try:
                if "tasks" in events:
                    self._broadcast_tasks()
                elif "board" in events:
                    self._broadcast_pages({"type": "board", "board": self.board_state()})
                if time.monotonic() >= next_ping:
                    next_ping = time.monotonic() + PING_S
                    self._ping_all()
            except Exception:  # Never let the thread die: live updates would stop for good
                log.exception("Live update failed")

    def _snapshot(self) -> tuple[list[_Page], list[_Board]]:
        with self._lock:
            return list(self._pages), list(self._boards)

    def _broadcast_pages(self, message: dict) -> None:
        pages, _ = self._snapshot()
        if not pages:
            return
        text = json.dumps(message, ensure_ascii=False)
        for page in pages:
            try:
                page.ws.send_text(text)
            except Closed:
                pass  # Its thread notices and removes it

    def _broadcast_tasks(self) -> None:
        _, boards = self._snapshot()
        for board in boards:
            self._send_list(board)
        self._broadcast_pages({"type": "tasks", **self.page_state()})

    def _ping_all(self) -> None:
        pages, boards = self._snapshot()
        for page in pages:
            if not page.still_logged_in():
                log.info("Session of page %s expired: closing", page.ws.peer)
                page.ws.close(CLOSE_NOT_LOGGED_IN, "not logged in")
                continue
            try:
                page.ws.ping()
            except Closed:
                pass
        for board in boards:
            try:
                board.ws.ping()
            except Closed:
                pass
