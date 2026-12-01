/*
  tasks_client.h - Downloads the task list from the tasks server, in the background
  ---------------------------------------------------------------------------------
  The board asks the server (server/ in this repo) for the tasks:

    GET <TASKS_URL>/api/board/tasks
        X-Token:        TASKS_TOKEN (secrets.h)
        If-None-Match:  "<hash of the list the board holds>"

  200: a new list (format in tasks.h), with its hash in the ETag. 304: the board already
  holds the current one. The server never connects to the board, so it can live on the
  internet (TASKS_URL = https://...) or on a PC of the same network (http://<ip>:8765).

  An HTTPS request takes 1-3 s at 80 MHz (most of it the TLS handshake). So that the
  screen and the buttons never wait for it, it runs in its own FreeRTOS task on the other
  core (TASKS_FETCH_CORE): tasksFetchStart() hands it over and returns at once, and the
  sketch picks up the result with tasksFetchPoll() from loop(). The TaskList is only read
  and changed there, in the sketch's own task: the download never touches it.

  Started every TASKS_POLL_SEC with POWER_SAVING off, once per WiFi window with it on.
*/
#pragma once

#include <stdint.h>
#include <time.h>

#include "../model/tasks.h"

enum class TasksFetch : uint8_t {
  None,       // Nothing finished since the last poll (idle or still downloading)
  Updated,    // New list stored
  Unchanged,  // The server answered 304: the board holds the current list
  Failed,     // Server unreachable, refused or malformed answer (see Serial)
};

// Hook that receives the server clock from the header of a new list, before it is stored
// (see onRemoteTime in the sketch).
using ServerTimeHook = void (*)(time_t serverNow);

// Creates the download task. Call once from setup().
void tasksClientBegin(ServerTimeHook serverTime);

// Starts a download in the background. False (nothing started) without WiFi or while one
// is still running. `now` sets the system clock when it is not set: TLS needs it to
// check the certificate dates.
bool tasksFetchStart(const TaskList &tasks, time_t now);

// A download is running: keep WiFi up and the CPU awake (no light sleep) until it ends.
bool tasksFetchBusy();

// Applies a finished download to `tasks` (stamped with `now`) and returns what happened;
// None while nothing finished. Call from loop().
TasksFetch tasksFetchPoll(TaskList &tasks, time_t now);

// Unix time of the last answer from the server (200 or 304), 0 if none since boot.
time_t tasksClientLastContact();
