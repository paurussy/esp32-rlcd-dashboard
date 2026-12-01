"""
board_status.py - What the page shows about the board
-----------------------------------------------------
The board downloads the tasks (GET /api/board/tasks) every minute, or once per WiFi
window with its power saving on, and sends the hash of the list it holds. Remembering
the last request is enough to tell the page whether the latest change is on the board.
"""

import threading
import time


class BoardStatus:
    def __init__(self, seen_warning_min: int):
        self._lock = threading.Lock()
        self._seen_warning_s = seen_warning_min * 60
        self._last_seen = 0      # Epoch seconds of the last authorized request (0 = never, since start)
        self._board_hash = ""    # Hash of the list the board holds after that request
        self._client = ""        # Its User-Agent (firmware version)

    def seen(self, board_hash: str, client: str) -> None:
        with self._lock:
            self._last_seen = int(time.time())
            self._board_hash = board_hash
            self._client = client[:80]

    def snapshot(self, current_hash: str) -> dict:
        with self._lock:
            last_seen, board_hash, client = self._last_seen, self._board_hash, self._client
        return {"last_seen": last_seen,
                "up_to_date": bool(last_seen) and board_hash == current_hash,
                "missing": bool(last_seen) and time.time() - last_seen > self._seen_warning_s,
                "seen_warning_min": self._seen_warning_s // 60,
                "client": client}
