/*
  config.h - Project-wide configuration
  -------------------------------------
  Every tunable value (pins, timings, thresholds, time zone...) lives here.
  WiFi credentials are kept out of version control in secrets.h.
*/
#pragma once

#include <stdint.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "secrets.h not found: copy secrets.example.h to secrets.h and set your WiFi credentials."
#endif

// Each feature is turned on by its settings in secrets.h and ignored (no screen, no
// endpoint) when they are missing or empty. Older secrets.h files predate them.
#ifndef CALENDAR_TOKEN
#define CALENDAR_TOKEN ""
#endif
#ifndef TASKS_TOKEN
#define TASKS_TOKEN ""
#endif
#ifndef TASKS_URL
#define TASKS_URL ""
#endif

// ============================================================
//                          PINOUT
// ============================================================
// Taken from the official Waveshare repository:
// https://github.com/waveshareteam/ESP32-S3-RLCD-4.2

// ST7305 reflective LCD (SPI)
constexpr int PIN_LCD_SCK  = 11;
constexpr int PIN_LCD_MOSI = 12;
constexpr int PIN_LCD_DC   = 5;
constexpr int PIN_LCD_CS   = 40;
constexpr int PIN_LCD_RST  = 41;

// I2C bus (SHTC3, PCF85063, audio codecs)
constexpr int PIN_I2C_SDA = 13;
constexpr int PIN_I2C_SCL = 14;

// Battery voltage sense (behind a 1/3 resistor divider)
constexpr int PIN_BATTERY_ADC = 4;

// ES8311 audio codec (I2S) and speaker amplifier enable
constexpr int PIN_I2S_MCLK = 16;
constexpr int PIN_I2S_BCLK = 9;
constexpr int PIN_I2S_WS   = 45;
constexpr int PIN_I2S_DOUT = 8;
constexpr int PIN_AUDIO_PA = 46;

// KEY and BOOT buttons (active low). BOOT is only special while the chip resets
// (held, it enters download mode); afterwards it is a normal button.
constexpr int PIN_BUTTON_KEY  = 18;
constexpr int PIN_BUTTON_BOOT = 0;

// ============================================================
//                        PERIPHERALS
// ============================================================
constexpr uint32_t SERIAL_BAUD   = 115200;
constexpr uint32_t I2C_FREQ_HZ   = 400000;

constexpr uint8_t I2C_ADDR_SHTC3    = 0x70;  // Temperature / humidity sensor
constexpr uint8_t I2C_ADDR_PCF85063 = 0x51;  // Real-time clock
constexpr uint8_t I2C_ADDR_ES8311   = 0x18;  // Audio codec (speaker)

// ============================================================
//                        POWER SAVING
// ============================================================
// true  (default): built to run on battery. The CPU light-sleeps between minutes and
//       WiFi is only on during short windows (WIFI_WINDOW_* below) within the
//       active hours; the PC pushes the calendar and the board downloads the tasks
//       inside those windows.
// false: for a board that is always on USB. WiFi stays connected 24/7 (reconnecting
//       if it drops), the board never sleeps, the clock shows the seconds and the
//       screen is redrawn every second, the PC checks every minute at any hour
//       and pushes only what changed, the tasks arrive live over a WebSocket
//       (TASKS_LIVE), the header shows no battery level and there is no
//       "No update from the PC" warning. The WIFI_WINDOW_* and WIFI_ACTIVE_*
//       settings are ignored.
// Must match power_saving in the [esp32] section of pc/config.ini (then run
// pc/install_tasks.ps1 again so the calendar task is scheduled every minute).
constexpr bool POWER_SAVING = false;

// ============================================================
//                       NETWORK & TIME
// ============================================================
constexpr const char *NTP_SERVER_PRIMARY   = "pool.ntp.org";
constexpr const char *NTP_SERVER_SECONDARY = "time.google.com";

// POSIX TZ string. Default: Europe/Madrid (CET/CEST with automatic DST).
constexpr const char *TIMEZONE = "CET-1CEST,M3.5.0,M10.5.0/3";

constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 10000;
constexpr uint32_t NTP_RESPONSE_TIMEOUT_MS = 8000;

// WiFi is off except during short windows, one every WIFI_WINDOW_PERIOD_MIN
// minutes (within the active hours below): it opens at minute 14, 29, 44, 59 (period - 1) and closes at 01, 16,
// 31, 46 (or as soon as the work is done). The PC bridge pushes the calendar
// inside the window (see pc/) and the board downloads the tasks from the server.
constexpr uint32_t WIFI_WINDOW_PERIOD_MIN = 15;
constexpr uint32_t WIFI_WINDOW_OPEN_BEFORE_MIN = 1;   // Opens this many minutes before the slot
constexpr uint32_t WIFI_WINDOW_CLOSE_AFTER_MIN = 1;   // Closes this many minutes after it

// Windows only exist for slots from WIFI_ACTIVE_FROM_HOUR:00 up to (not including)
// WIFI_ACTIVE_UNTIL_HOUR:00: the first one opens at 07:59, the last one closes at
// 16:46. Outside those hours WiFi stays off. pc/rlcd/board.py must use the same hours.
constexpr uint32_t WIFI_ACTIVE_FROM_HOUR  = 8;
constexpr uint32_t WIFI_ACTIVE_UNTIL_HOUR = 17;

// A window closes early when the PC has not pushed anything this long after it
// opened (or after its last push): the calendar bridge pushes as soon as it opens.
// Without the calendar it closes right after the tasks are downloaded.
constexpr uint32_t WIFI_WINDOW_IDLE_SEC = 45;

// The window that finds the last NTP sync older than NTP_RESYNC_MIN also
// re-syncs the RTC. After a failed attempt WiFi is switched on briefly just for
// the sync, within the active hours: first after NTP_RETRY_MIN minutes, then
// the wait doubles with each failure up to NTP_RETRY_MAX_MIN.
constexpr uint32_t NTP_RESYNC_MIN    = 60;
constexpr uint32_t NTP_RETRY_MIN     = 5;
constexpr uint32_t NTP_RETRY_MAX_MIN = 60;

// ============================================================
//                          SENSORS
// ============================================================
// Compensates for the board's self-heating (degrees C). The official Waveshare
// example uses -4 with the chip always awake at full speed; with light sleep
// and WiFi mostly off the board runs much cooler, so this is an estimate.
// Tune it against a trusted thermometer: offset = reference - raw reading.
constexpr float TEMP_OFFSET_C = -2.0f;

// The charts always fill their width. With HISTORY_SIZE points they start at one
// point per minute and, whenever full, merge into the next resolution (each one
// a multiple of the previous): 96 min, then 8 h, then 24 h, which then scrolls.
constexpr int      HISTORY_SIZE = 96;
constexpr int      HISTORY_LEVELS = 3;
constexpr uint32_t HISTORY_LEVELS_MIN[HISTORY_LEVELS] = {1, 5, 15};
// The history is saved in flash this often (and restored after a restart, with a gap
// for the time the board was off): 96 small writes a day, nothing for the flash.
constexpr uint32_t HISTORY_SAVE_EVERY_MIN = 15;
// After power-on the readings are left out of the charts for this long (shown as a
// gap) while the board warms up and the sensor settles.
constexpr uint32_t HISTORY_WARMUP_MIN = 10;

// ============================================================
//                          BATTERY
// ============================================================
constexpr float BATTERY_DIVIDER_RATIO = 3.0f;   // V_battery = V_pin * ratio
constexpr int   BATTERY_ADC_SAMPLES   = 16;     // Averaged per reading
constexpr float BATTERY_SMOOTHING     = 0.3f;   // EMA weight of each new reading (one per minute)
constexpr float BATTERY_ABSENT_BELOW_V = 2.5f;  // Below this: USB power only
constexpr float BATTERY_FULL_ABOVE_V   = 4.15f; // Above this: charging / charged

// ============================================================
//                 CALENDAR (PC PUSH) AND TASKS (PULL)
// ============================================================
// Calendar: a PC program (pc/calendar_bridge) pushes today's Outlook meetings to
// http://<MDNS_HOSTNAME>.local/calendar. Enabled by CALENDAR_TOKEN in secrets.h; it
// also enables the speaker (meeting beeps). The board only listens during the WiFi
// windows, so the PC must push inside them.
// Tasks: the board gets them from the tasks server (server/) at TASKS_URL, live over a
// WebSocket without POWER_SAVING, or downloaded once per WiFi window with it.
// Enabled by TASKS_URL and TASKS_TOKEN in secrets.h.
// Each feature adds a screen; with more than one, the KEY button switches between them.
constexpr bool CALENDAR_ENABLED = sizeof(CALENDAR_TOKEN) > 1;
constexpr bool TASKS_ENABLED = sizeof(TASKS_TOKEN) > 1 && sizeof(TASKS_URL) > 1;
constexpr bool PUSH_ENABLED = CALENDAR_ENABLED;  // The push server only receives the calendar
constexpr int  PAGE_COUNT = 1 + (CALENDAR_ENABLED ? 1 : 0) + (TASKS_ENABLED ? 1 : 0);

constexpr const char *MDNS_HOSTNAME = "rlcd-dashboard";
constexpr uint16_t PUSH_HTTP_PORT = 80;

constexpr int      CALENDAR_MAX_EVENTS       = 16;  // Kept in RAM
constexpr int      CALENDAR_VISIBLE_EVENTS   = 5;   // Current event + upcoming ones
constexpr uint32_t CALENDAR_ALERT_EARLY_MIN  = 5;   // First beep, minutes before start
constexpr uint32_t CALENDAR_ALERT_LATE_SEC   = 60;  // Start alerts missed by more than this stay silent
// Warn when the PC hasn't pushed for this long (two missed 15 min windows). Only with
// POWER_SAVING: without it the PC pushes only on changes, so silence is normal.
constexpr uint32_t CALENDAR_STALE_MIN        = 35;

// Tasks
constexpr int      TASKS_MAX_ITEMS = 20;  // Kept in RAM (server/tasks_server/board_format.py must use the same)
// Warn when no download succeeded for this long (two missed 15 min windows). Only with POWER_SAVING.
constexpr uint32_t TASKS_STALE_MIN = 35;
// Without POWER_SAVING the board keeps a WebSocket open to the server (live updates): a
// change on the page shows up within a second. The server pings it every 25 s; after
// TASKS_WS_PING_TIMEOUT_SEC of silence the connection is taken as lost and opened again,
// after 5 s and then longer waits, up to TASKS_WS_RECONNECT_MAX_SEC.
constexpr bool     TASKS_LIVE = true;
constexpr uint32_t TASKS_WS_PING_TIMEOUT_SEC = 75;
constexpr uint32_t TASKS_WS_RECONNECT_MAX_SEC = 60;
// Without POWER_SAVING and without live updates (TASKS_LIVE off, or a server without
// them): how often the tasks are downloaded (a 304 with no body when unchanged).
// After how long without hearing from the server the screen shows "Server offline since HH:MM".
constexpr uint32_t TASKS_POLL_SEC = 60;
constexpr uint32_t TASKS_SERVER_OFFLINE_MIN = 3;
// Per request (connection, TLS handshake and answer each get this long)
constexpr uint32_t TASKS_HTTP_TIMEOUT_MS = 8000;
// The download runs in its own FreeRTOS task, so the screen and the buttons never wait for
// it: on core 0 (loop() runs on core 1), with a stack deep enough for the TLS handshake.
constexpr int      TASKS_FETCH_CORE = 0;
constexpr uint32_t TASKS_FETCH_STACK_BYTES = 12288;

// Without POWER_SAVING the calendar bridge checks in every minute (GET /status): after this
// long without hearing from it, the calendar screen shows "PC offline since HH:MM".
constexpr uint32_t PC_OFFLINE_MIN = 3;

// While the clock has never been synced, the time the PC (calendar push) or the tasks
// server sends sets it when the RTC lost power, or when it is this far off.
constexpr uint32_t PC_TIME_MAX_SKEW_SEC = 120;

// Beeps
constexpr uint32_t AUDIO_SAMPLE_RATE = 16000;
constexpr uint32_t BEEP_FREQ_HZ      = 1000;
constexpr int      BEEP_VOLUME_PCT   = 60;     // Sample amplitude, 0..100
constexpr bool     BEEP_ON_BOOT      = true;   // Short test beep after startup

constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;
// BOOT: a second click this soon makes a double click (not used by any screen
// now, Button::poll(false) skips it), and held this long it is a long press.
constexpr uint32_t BUTTON_DOUBLE_CLICK_MS = 400;
constexpr uint32_t BUTTON_LONG_PRESS_MS = 1000;

// ============================================================
//                            POWER
// ============================================================
// With POWER_SAVING the screen refreshes once per minute (or on a KEY press), the CPU
// light-sleeps in between (the reflective LCD keeps the image, only with
// POWER_SAVING) and Bluetooth is never started. USB serial output is interrupted
// while the board sleeps.
constexpr uint32_t CPU_FREQ_MHZ = 80;

// Wake up slightly after the minute rolls over, so the RTC already shows it.
constexpr uint32_t SLEEP_WAKE_MARGIN_MS = 200;

// ============================================================
//                          MAIN LOOP
// ============================================================
// Pace of the loop while awake (WiFi window open, beep playing, KEY held).
constexpr uint32_t LOOP_DELAY_MS = 20;

// Without POWER_SAVING: how often the WiFi link is checked, and how long a drop is left
// to the WiFi driver's own reconnection before a full reconnect.
constexpr uint32_t WIFI_LINK_CHECK_MS = 5000;
constexpr uint32_t WIFI_RECONNECT_AFTER_MS = 20000;
