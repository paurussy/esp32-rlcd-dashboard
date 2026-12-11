"""
board_status.py - What the page shows about the boards
------------------------------------------------------
Several boards may show the same list. Each one says who it is (X-Board-Id, from its
MAC address) and which list it holds (the hash of it):

  - Live (power saving off): over its WebSocket (/api/board/ws), when it connects and
    after each list it receives. It stays connected: the page counts it as connected.
  - Polling (power saving on, or an older firmware): with each GET /api/board/tasks,
    every minute or once per WiFi window.

Boards without X-Board-Id (older firmware) are told apart by IP and User-Agent.
Remembering the last word of each board is enough to tell the page whether the latest
change is on all of them, and how many there are.
"""

import threading
import time

FORGET_AFTER_S = 7 * 86400  # A board not seen for a week is no longer listed


class BoardStatus:
    def __init__(self, seen_warning_min: int):
        self._lock = threading.Lock()
        self._seen_warning_s = seen_warning_min * 60
        # board id -> {"last_seen": epoch s, "hash": list it holds, "client": User-Agent, "live": open WebSockets}
        self._boards: dict[str, dict] = {}

    @staticmethod
    def board_id(sent_id: str, ip: str, client: str) -> str:
        """The id the board sent (hex, from its MAC), or one made from its address for older firmware."""
        sent_id = sent_id.strip().lower()
        if sent_id and len(sent_id) <= 32 and all(c in "0123456789abcdef:-" for c in sent_id):
            return sent_id.replace(":", "").replace("-", "")
        return f"{ip}|{client[:40]}"

    def _board(self, board_id: str) -> dict:
        board = self._boards.get(board_id)
        if board is None:
            board = self._boards[board_id] = {"last_seen": 0, "hash": "", "client": "", "live": 0}
        return board

    def seen(self, board_id: str, board_hash: str, client: str) -> None:
        """The board holds the list with `board_hash` (a request, a WebSocket hello or receipt)."""
        with self._lock:
            board = self._board(board_id)
            board["last_seen"] = int(time.time())
            board["hash"] = board_hash[:16]
            board["client"] = client[:80]

    def connected(self, board_id: str, client: str) -> None:
        with self._lock:
            board = self._board(board_id)
            board["live"] += 1
            board["last_seen"] = int(time.time())
            board["client"] = client[:80]

    def disconnected(self, board_id: str) -> None:
        with self._lock:
            board = self._boards.get(board_id)
            if board:
                board["live"] = max(0, board["live"] - 1)
                board["last_seen"] = int(time.time())

    def snapshot(self, current_hash: str) -> dict:
        """For the page. The first fields describe all the boards together:

            last_seen         The most recent word from any board (0 = none since the server started)
            up_to_date        Every board seen recently holds the current list
            missing           No board seen for seen_warning_min
            count             Boards seen recently (or connected)
            connected         Boards with their WebSocket open (instant updates)
            current           How many of the `count` hold the current list
            boards            Each one: id, last_seen, up_to_date, live, client
        """
        now = time.time()
        with self._lock:
            for board_id in [k for k, b in self._boards.items()
                             if not b["live"] and now - b["last_seen"] > FORGET_AFTER_S]:
                del self._boards[board_id]
            boards = [{"id": board_id, "last_seen": b["last_seen"], "up_to_date": b["hash"] == current_hash,
                       "live": b["live"] > 0, "client": b["client"]}
                      for board_id, b in self._boards.items()]
        boards.sort(key=lambda b: b["last_seen"], reverse=True)
        recent = [b for b in boards if b["live"] or now - b["last_seen"] <= self._seen_warning_s]
        last_seen = boards[0]["last_seen"] if boards else 0
        current = sum(1 for b in recent if b["up_to_date"])
        return {"last_seen": last_seen,
                "up_to_date": bool(recent) and current == len(recent),
                "missing": bool(boards) and not recent,
                "seen_warning_min": self._seen_warning_s // 60,
                "client": boards[0]["client"] if boards else "",
                "count": len(recent),
                "connected": sum(1 for b in recent if b["live"]),
                "current": current,
                "boards": boards}
