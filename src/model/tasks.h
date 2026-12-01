/*
  tasks.h - Pending tasks downloaded from the tasks server
  --------------------------------------------------------
  No hardware access: the sketch feeds it the body the server sends (see tasks_client.h)
  and the UI reads the list. Sync is one way, server => board: each body replaces the
  whole list.

  Format (UTF-8 text, one record per line, fields separated by tabs), already in display
  order (the order set on the page). Header in push_body.h:
    v2    <server_now_epoch>  <content_hash>  <pending_on_server>
    <id>  <priority 0|1>      <text>
  <pending_on_server> is how many pending tasks there are: the server sends at most
  TASKS_MAX_ITEMS. Bodies with a v1 header (no hash, no total) are still accepted.
*/
#pragma once

#include <stdint.h>
#include <time.h>

#include "../../config.h"

struct Task {
  uint32_t id = 0;
  bool high = false;  // High priority
  char text[64] = "";
};

class TaskList {
public:
  // Replaces the list with the received tasks (latest version wins). Returns the number
  // of tasks received, or -1 if the body is malformed (the old list is kept).
  int update(const char *body, time_t receivedAt);

  // The server confirmed the list is current (304): it counts as up to date as of `at`.
  void markChecked(time_t at)
  {
    if (hasData()) _lastUpdate = at;
  }

  // Tasks received beyond TASKS_MAX_ITEMS in the last update.
  int dropped() const { return _dropped; }

  int count() const { return _count; }
  // Pending tasks on the server: at least count(), more when they did not all fit.
  int total() const { return _total; }
  const Task &at(int i) const { return _tasks[i]; }
  bool hasData() const { return _lastUpdate != 0; }
  time_t lastUpdate() const { return _lastUpdate; }
  // Hash of the content, as computed by the server ("" for v1 bodies or no data yet).
  // Sent back in If-None-Match, so an unchanged list costs a 304.
  const char *hash() const { return _hash; }

private:
  Task _tasks[TASKS_MAX_ITEMS];
  int _count = 0;
  int _dropped = 0;
  int _total = 0;
  time_t _lastUpdate = 0;
  char _hash[17] = "";
};
