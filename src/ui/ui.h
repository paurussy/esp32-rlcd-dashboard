/*
  ui.h - Screen rendering: dashboard (clock, sensor cards), calendar and tasks
  ----------------------------------------------------------------
  Depends only on U8g2 and never touches hardware: the sketch fills a
  DashboardState (and a CalendarView or TasksView) and calls the ui*() functions.
*/
#pragma once

#include <U8g2lib.h>
#include <math.h>

#include "../model/calendar.h"
#include "../model/date_time.h"
#include "../model/history.h"
#include "../model/tasks.h"

// Which sensor cards the dashboard shows; a single one gets the full width.
enum class ChartView { Both, Temperature, Humidity };

struct DashboardState {
  // Network
  bool wifiConnected = false;
  int wifiRssi = -100;
  char ipAddress[16] = "";

  // Clock
  bool rtcPresent = false;
  bool timeSynced = false;      // Set from NTP at least once
  bool rtcTimeInvalid = false;  // RTC lost power and was never re-synced
  time_t lastNtpSync = 0;       // Unix time of the last NTP sync, 0 if none
  bool clockFromPc = false;     // Not synced yet, but set from the time the PC sent
  DateTime now;
  bool showSeconds = false;     // Screen redrawn every second (POWER_SAVING off)

  // Environment
  bool sensorPresent = false;
  float temperature = NAN;
  float humidity = NAN;
  const History *history = nullptr;
  ChartView chartView = ChartView::Both;

  // Meeting beeps silenced (icon in the header)
  bool alertsMuted = false;

  // Power (battery level hidden when POWER_SAVING is off: the board lives on USB)
  bool showBattery = true;
  bool batteryPresent = false;
  bool batteryCharging = false;
  int batteryPercent = 0;

  uint32_t uptimeSec = 0;

  // Page indicator in the header (no dots with a single page)
  int page = 0;
  int pageCount = 1;
};

struct CalendarView {
  time_t now = 0;                   // Unix time; formatted with the local time zone
  const CalendarEvent *events[CALENDAR_VISIBLE_EVENTS] = {};  // Not finished yet, current first
  int count = 0;
  bool hasData = false;             // Received at least one push from the PC
  time_t lastUpdate = 0;
  bool stale = false;               // No push for CALENDAR_STALE_MIN minutes
  bool pcOffline = false;           // POWER_SAVING off: no sign of the PC for PC_OFFLINE_MIN
  time_t lastContact = 0;           // Last sign of the PC
};

struct TasksView {
  time_t now = 0;                   // Unix time; formatted with the local time zone
  const TaskList *list = nullptr;   // Pending tasks, in display order
  int selected = 0;                 // Index into `list`
  bool hasData = false;             // Downloaded at least once from the tasks server
  time_t lastUpdate = 0;            // Last download that found the list current (200 or 304)
  bool stale = false;               // No download for TASKS_STALE_MIN minutes
  bool serverOffline = false;       // POWER_SAVING off: no answer for TASKS_SERVER_OFFLINE_MIN
  time_t lastContact = 0;           // Last answer from the server
};

void uiDrawSplash(U8G2 &g, const char *message);
void uiDrawDashboard(U8G2 &g, const DashboardState &s);

// Header and footer status come from `s`; the clock is not drawn.
void uiDrawCalendar(U8G2 &g, const DashboardState &s, const CalendarView &c);

// Same header and footer; the selected task is highlighted.
void uiDrawTasks(U8G2 &g, const DashboardState &s, const TasksView &t);
