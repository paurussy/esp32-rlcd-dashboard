#include "tasks_client.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/time.h>

#include <atomic>

#include "../../config.h"
#include "../model/push_body.h"

namespace {

// The server cuts the list to what the board keeps: a full one is ~1.5 KB
constexpr int MAX_BODY_BYTES = 8192;
constexpr time_t MIN_VALID_EPOCH = 1700000000;  // 2023: anything earlier is not a real clock
constexpr const char *ENDPOINT = "/api/board/tasks";

// Handshake between the sketch (loop) and the download task. Only the owner of each
// state writes the shared data below: the sketch in Idle, the download in Requested/Running,
// the sketch again in Done.
enum class State : uint8_t { Idle, Requested, Running, Done };
std::atomic<State> g_state{State::Idle};
TaskHandle_t g_worker = nullptr;

// Request (written by the sketch before handing it over)
char g_hash[17] = "";
// Answer (written by the download task before Done)
int g_code = 0;
String g_body;

// Only touched by the sketch
ServerTimeHook g_serverTime = nullptr;
time_t g_lastContact = 0;

bool isHttps() { return strncmp(TASKS_URL, "https://", 8) == 0; }

// TASKS_URL without a trailing slash, plus the endpoint
String endpointUrl()
{
  String url = TASKS_URL;
  while (url.endsWith("/")) url.remove(url.length() - 1);
  return url + ENDPOINT;
}

// The certificate check needs the system clock; after a failed NTP sync it may be unset
void ensureSystemClock(time_t now)
{
  if (time(nullptr) >= MIN_VALID_EPOCH || now < MIN_VALID_EPOCH) return;
  struct timeval tv = {now, 0};
  settimeofday(&tv, nullptr);
}

const char *hint(int code)
{
  switch (code) {
    case 401: return " (TASKS_TOKEN does not match TASKS_BOARD_TOKEN on the server)";
    case 403: return " (refused by the proxy: with Cloudflare, add the WAF skip rule for /api/board/)";
    case 404: return " (check TASKS_URL: it must point at the tasks server)";
    case 429: return " (too many wrong tokens: wait a minute)";
    default:  return "";
  }
}

// One GET, in the download task. Leaves the HTTP code (negative: no answer) and, on a 200,
// the body in g_code / g_body.
void download(NetworkClient &client)
{
  HTTPClient http;
  g_code = 0;
  g_body = "";
  if (!http.begin(client, endpointUrl())) {
    g_code = HTTPC_ERROR_CONNECTION_REFUSED;
    return;
  }
  http.setConnectTimeout(TASKS_HTTP_TIMEOUT_MS);
  http.setTimeout(TASKS_HTTP_TIMEOUT_MS);
  http.setReuse(false);
  http.setUserAgent("rlcd-dashboard");
  http.addHeader("X-Token", TASKS_TOKEN);
  if (g_hash[0] != '\0') http.addHeader("If-None-Match", String("\"") + g_hash + "\"");

  g_code = http.GET();
  if (g_code == HTTP_CODE_OK) {
    if (http.getSize() > MAX_BODY_BYTES) {
      Serial.printf("[tasks] Answer too large (%d bytes)\n", http.getSize());
      g_code = HTTPC_ERROR_TOO_LESS_RAM;
    } else {
      g_body = http.getString();
    }
  }
  http.end();
}

// The download task: sleeps until tasksFetchStart() wakes it, downloads, reports Done.
void worker(void *)
{
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (g_state.load() != State::Requested) continue;
    g_state.store(State::Running);

    if (isHttps()) {
      NetworkClientSecure client;
      client.useBuiltinCACertBundle();  // Public CAs: the server's certificate may change issuer
      client.setHandshakeTimeout((TASKS_HTTP_TIMEOUT_MS + 999) / 1000);
      download(client);
    } else {
      NetworkClient client;
      download(client);
    }
    g_state.store(State::Done);
  }
}

}  // namespace

void tasksClientBegin(ServerTimeHook serverTime)
{
  g_serverTime = serverTime;
  if (!TASKS_ENABLED || g_worker) return;
  // The TLS handshake needs a deep stack. Core 0 runs the WiFi driver; loop() runs on core 1.
  xTaskCreatePinnedToCore(worker, "tasks_fetch", TASKS_FETCH_STACK_BYTES, nullptr, 1, &g_worker,
                          TASKS_FETCH_CORE);
  if (!g_worker) Serial.println("[tasks] Could not create the download task");
}

bool tasksFetchStart(const TaskList &tasks, time_t now)
{
  if (!TASKS_ENABLED || !g_worker || WiFi.status() != WL_CONNECTED) return false;
  if (g_state.load() != State::Idle) return false;  // One at a time (or a result not picked up yet)

  if (isHttps()) ensureSystemClock(now);
  strlcpy(g_hash, tasks.hash(), sizeof(g_hash));
  g_state.store(State::Requested);
  xTaskNotifyGive(g_worker);
  return true;
}

bool tasksFetchBusy()
{
  const State s = g_state.load();
  return s == State::Requested || s == State::Running;
}

TasksFetch tasksFetchPoll(TaskList &tasks, time_t now)
{
  if (g_state.load() != State::Done) return TasksFetch::None;

  TasksFetch result = TasksFetch::Failed;
  if (g_code == HTTP_CODE_NOT_MODIFIED) {
    g_lastContact = now;
    tasks.markChecked(now);
    result = TasksFetch::Unchanged;
  } else if (g_code == HTTP_CODE_OK) {
    g_lastContact = now;
    if (g_serverTime) {
      const time_t serverNow = peekPcNow(g_body.c_str());
      if (serverNow > 0) g_serverTime(serverNow);
    }
    const int count = tasks.update(g_body.c_str(), now);
    if (count < 0) {
      Serial.println("[tasks] Malformed answer from the server");
    } else {
      Serial.printf("[tasks] Received %d tasks (%d pending on the server)\n", count, tasks.total());
      if (tasks.dropped() > 0) {
        Serial.printf("[tasks] %d more tasks left out (TASKS_MAX_ITEMS = %d)\n", tasks.dropped(), TASKS_MAX_ITEMS);
      }
      result = TasksFetch::Updated;
    }
  } else if (g_code < 0) {
    Serial.printf("[tasks] Server unreachable: %s\n", HTTPClient::errorToString(g_code).c_str());
  } else {
    Serial.printf("[tasks] Server answered %d%s\n", g_code, hint(g_code));
  }

  g_body = "";  // Free it now: the next download fills it again
  g_state.store(State::Idle);
  return result;
}

time_t tasksClientLastContact()
{
  return g_lastContact;
}
