/*
  push_server.h - HTTP endpoints that receive what the calendar bridge pushes
  --------------------------------------------------------------------------
  Only the calendar is pushed (from a PC on the same network): the tasks are downloaded
  by the board from the tasks server (see tasks_client.h).

    POST /calendar   Body in the format described in calendar.h.
                     Header X-Token must match CALENDAR_TOKEN (secrets.h).
    GET  /calendar   Current events, for debugging (same header).
    GET  /status     What the board holds, one "key<TAB>value" per line (same header):
                       boot_id       Random number picked at boot (changes on restart)
                       uptime        Seconds since boot
                       calendar      Hash of the calendar it holds ("" = none)
                       clock_valid   1 when the clock is trustworthy (NTP or a kept RTC)
                       power_saving  POWER_SAVING in config.h (1/0)
                       windows       WIFI_WINDOW_PERIOD_MIN, _OPEN_BEFORE_MIN, _CLOSE_AFTER_MIN,
                                     WIFI_ACTIVE_FROM_HOUR, _UNTIL_HOUR (tab separated)
                       free_heap     Bytes
                     The PC compares the hash with its own and only pushes when it differs.
  Every authorized request also counts as a sign of life from the PC (see
  pushServerLastContact). Also announces the board as <MDNS_HOSTNAME>.local. Only
  reachable while the WiFi window is open (see WIFI_WINDOW_PERIOD_MIN), or always with
  POWER_SAVING off.
*/
#pragma once

#include <stdint.h>
#include <time.h>

#include "../model/calendar.h"

enum : uint8_t {
  PUSH_CALENDAR = 1,
};

struct PushHooks {
  time_t (*now)() = nullptr;           // Current Unix time (UTC seconds). Required.
  void (*pcTime)(time_t) = nullptr;    // PC clock from the header of a push, before it is stored
  bool (*clockValid)() = nullptr;      // For GET /status
};

// Registers the routes.
void pushServerBegin(Calendar *calendar, const PushHooks &hooks);

// Listen and announce the mDNS name while WiFi is up (a WiFi window); stop
// before switching the radio off.
void pushServerStart();
void pushServerStop();

// Handles pending requests (nothing when not started). Returns the PUSH_* flags of what
// was updated.
uint8_t pushServerLoop();

// Unix time of the last authorized request, 0 if none since boot.
time_t pushServerLastContact();
