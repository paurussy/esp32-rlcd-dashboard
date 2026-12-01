"""
board_format.py - The body the board downloads from GET /api/board/tasks
------------------------------------------------------------------------
Plain UTF-8 text, one record per line, fields separated by tabs. The format is defined
by the firmware (src/model/push_body.h for the header, src/model/tasks.h for the lines);
the limits below must match it.

    v2      <server_now_epoch>  <content_hash>  <pending_on_server>
    <id>    <priority 0|1>      <text>

The board keeps <content_hash> and sends it back in If-None-Match on its next request,
so an unchanged list costs a 304 with no body.
"""

import hashlib
import time

# ---------------- Board limits (must match config.h and src/model/tasks.h) ----------------
TASKS_MAX_ITEMS = 20   # TASKS_MAX_ITEMS in config.h
TASK_TEXT_BYTES = 63   # Task::text[64] in src/model/tasks.h


def fit_utf8(text: str, max_bytes: int) -> str:
    """`text` cut to at most `max_bytes` bytes of UTF-8, never in the middle of a character."""
    data = text.encode("utf-8")
    if len(data) <= max_bytes:
        return text
    return data[:max_bytes].decode("utf-8", errors="ignore")


def content_hash(content: str) -> str:
    """16 hex characters: what the board stores (char[17]) and sends back."""
    return hashlib.sha256(content.encode("utf-8")).hexdigest()[:16]


def make_body(lines: list[str], extra: tuple = ()) -> tuple[str, str]:
    """The body (v2 header with the server time, the hash and `extra`, then `lines`) and its hash.

    The hash covers the extra fields too (the board shows them: the number of pending tasks),
    but not the time, so it only changes when what the board shows does.
    """
    content = "".join(line + "\n" for line in lines)
    extra = [str(e) for e in extra]
    key = content_hash("\t".join(extra) + "\n" + content if extra else content)
    header = "\t".join(["v2", str(int(time.time())), key, *extra])
    return header + "\n" + content, key
