/*
  tasks_client.h - Downloads the task list from the tasks server, in the background
  ---------------------------------------------------------------------------------
  The board gets the tasks from the server (server/ in this repo) in two ways:

  Live (POWER_SAVING off, TASKS_LIVE): a WebSocket kept open, so a change on the page
  shows up on the board within a second:

    GET <TASKS_URL>/api/board/ws   (upgrade)
        X-Token: TASKS_TOKEN (secrets.h), X-Board-Id: the MAC address
    board  -> "hash <hash of the list it holds>"
    server -> "ok", or a new list (the same body as below); then a new list on every change
    board  -> "got <hash>" after each list
    The server pings every 25 s; silence for TASKS_WS_PING_TIMEOUT_SEC means the connection
    is gone, and it is opened again (after 5 s, then longer up to TASKS_WS_RECONNECT_MAX_SEC).

  One download (at boot, once per WiFi window with POWER_SAVING on, and every
  TASKS_POLL_SEC when the server has no live endpoint):

    GET <TASKS_URL>/api/board/tasks
        X-Token:        TASKS_TOKEN (secrets.h)
        X-Board-Id:     the MAC address (the server's page counts the boards)
        If-None-Match:  "<hash of the list the board holds>"

    200: a new list (format in tasks.h), with its hash in the ETag. 304: the board already
    holds the current one.

  The board always opens the connection: the server never connects to the board, so it
  can live on the internet (TASKS_URL = https://...) behind the home router's NAT, or on
  a PC of the same network (http://<ip>:8765).

  An HTTPS connection takes 1-3 s at 80 MHz (most of it the TLS handshake). So that the
  screen and the buttons never wait for it, both run in one FreeRTOS task on the other
  core (TASKS_FETCH_CORE): tasksFetchStart() / tasksLiveStart() hand the work over and
  return at once, and the sketch picks up what arrived with tasksFetchPoll() from loop().
  The TaskList is only read and changed there, in the sketch's own task: the download
  task never touches it.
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

// Applies a finished download, or a list received live, to `tasks` (stamped with `now`)
// and returns what happened; None while nothing arrived. Call from loop().
TasksFetch tasksFetchPoll(TaskList &tasks, time_t now);

// Keeps the live connection up from now on (POWER_SAVING off): connects in the background
// and reconnects whenever it drops. Does nothing when already started. `tasks` gives the
// hash of the list the board holds; `now` sets the system clock for TLS when unset.
void tasksLiveStart(const TaskList &tasks, time_t now);

// Closes the live connection (before WiFi goes off). tasksLiveStart() opens it again.
void tasksLiveStop();

// The live connection is up.
bool tasksLiveConnected();

// No live updates: TASKS_LIVE is off, or the server has no live endpoint (an older server;
// asked again after 30 min). Download every TASKS_POLL_SEC instead.
bool tasksLiveUnsupported();

// Unix time of the last answer from the server (200 or 304), 0 if none since boot.
time_t tasksClientLastContact();
