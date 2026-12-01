/*
  secrets.example.h - Template for secrets.h
  ------------------------------------------
  Copy this file to secrets.h and fill in your values.
  secrets.h is listed in .gitignore and must never be committed.
*/
#pragma once

// 2.4 GHz network used to set the clock via NTP. Leave empty to disable WiFi.
#define WIFI_SSID     "your-ssid"
#define WIFI_PASSWORD "your-password"

// Each feature is turned on by its settings: leave them out (or empty) and that
// screen is ignored.

// Teams/Outlook calendar and meeting beeps: pushed by a PC on the same network
// (pc/calendar_bridge). Shared secret sent in its X-Token header: use the same
// value as [esp32] token in pc/config.ini.
#define CALENDAR_TOKEN "change-me"

// Task list: downloaded from the tasks server (server/). TASKS_URL is where it is
// reached: https://tasks.example.com behind Cloudflare, or http://<ip>:8765 on the
// same network. TASKS_TOKEN must match TASKS_BOARD_TOKEN in the server's .env.
#define TASKS_URL   "https://tasks.example.com"
#define TASKS_TOKEN "change-me-too"
