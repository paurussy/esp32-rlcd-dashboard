#include "tasks_client.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <sys/time.h>

#include <algorithm>
#include <atomic>
#include <memory>

#include "../../config.h"
#include "../model/push_body.h"

namespace {

// The server cuts the list to what the board keeps: a full one is ~1.5 KB
constexpr int MAX_BODY_BYTES = 8192;
constexpr time_t MIN_VALID_EPOCH = 1700000000;  // 2023: anything earlier is not a real clock
constexpr const char *ENDPOINT = "/api/board/tasks";
constexpr const char *LIVE_ENDPOINT = "/api/board/ws";
constexpr const char *USER_AGENT = "rlcd-dashboard";

// Live connection: first wait after it ends (doubles up to TASKS_WS_RECONNECT_MAX_SEC), and
// how long a server without /api/board/ws is left alone before trying again.
constexpr uint32_t LIVE_RETRY_FIRST_MS = 5000;
constexpr uint32_t LIVE_UNSUPPORTED_RETRY_MS = 30UL * 60 * 1000;
constexpr uint32_t LIVE_READ_STEP_MS = 20;  // Granularity of the waits for data (and for a stop)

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

// Live connection. g_liveWanted is set by the sketch; the rest by the download task,
// except the received list, handed over under g_liveMutex.
std::atomic<bool> g_liveWanted{false};
std::atomic<bool> g_liveConnected{false};
std::atomic<uint32_t> g_liveRefusedAtMs{0};  // A server without live updates answered (0 = none)
std::atomic<uint32_t> g_liveFrames{0};       // Messages and pings received: the server is there
SemaphoreHandle_t g_liveMutex = nullptr;
String g_liveBody;          // A list received live, not picked up yet (under g_liveMutex)
bool g_liveHasBody = false;
char g_liveHash[17] = "";   // The list the board holds, for the hello (under g_liveMutex)
uint32_t g_liveRetryMs = LIVE_RETRY_FIRST_MS;  // Download task only

// Only touched by the sketch
ServerTimeHook g_serverTime = nullptr;
time_t g_lastContact = 0;
uint32_t g_seenFrames = 0;

char g_boardId[13] = "";  // MAC address in hex: tells boards apart on the server's page

bool isHttps() { return strncmp(TASKS_URL, "https://", 8) == 0; }

// TASKS_URL without a trailing slash, plus the endpoint
String endpointUrl(const char *endpoint)
{
  String url = TASKS_URL;
  while (url.endsWith("/")) url.remove(url.length() - 1);
  return url + endpoint;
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

// ---------------------------------------------------------------------------
//  One download (GET /api/board/tasks)
// ---------------------------------------------------------------------------

// One GET, in the download task. Leaves the HTTP code (negative: no answer) and, on a 200,
// the body in g_code / g_body.
void download(NetworkClient &client)
{
  HTTPClient http;
  g_code = 0;
  g_body = "";
  if (!http.begin(client, endpointUrl(ENDPOINT))) {
    g_code = HTTPC_ERROR_CONNECTION_REFUSED;
    return;
  }
  http.setConnectTimeout(TASKS_HTTP_TIMEOUT_MS);
  http.setTimeout(TASKS_HTTP_TIMEOUT_MS);
  http.setReuse(false);
  http.setUserAgent(USER_AGENT);
  http.addHeader("X-Token", TASKS_TOKEN);
  http.addHeader("X-Board-Id", g_boardId);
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

void downloadOnce()
{
  if (isHttps()) {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();  // Public CAs: the server's certificate may change issuer
    client.setHandshakeTimeout((TASKS_HTTP_TIMEOUT_MS + 999) / 1000);
    download(client);
  } else {
    NetworkClient client;
    download(client);
  }
}

// ---------------------------------------------------------------------------
//  The live connection (WebSocket on /api/board/ws, see server/tasks_server/hub.py)
// ---------------------------------------------------------------------------
// A minimal RFC 6455 client: text messages, ping / pong and close, nothing fragmented.
// The board sends "hash <hash>" after connecting and "got <hash>" after each list; the
// server sends "ok" or a list (the body of GET /api/board/tasks), and pings every 25 s.

enum class LiveEnd : uint8_t {
  Stopped,      // tasksLiveStop(), WiFi gone or a download requested
  Lost,         // Connected, then the connection ended or went silent
  Failed,       // Could not connect, or the server refused
  Unsupported,  // The server has no live endpoint (older server): poll instead
};

struct Url {
  String host;
  uint16_t port = 0;
  String path;  // TASKS_URL's own path (if any) + the endpoint
};

Url parseUrl(const char *endpoint)
{
  Url url;
  String rest = TASKS_URL;
  const bool https = isHttps();
  rest.remove(0, https ? 8 : 7);  // "https://" or "http://"
  int slash = rest.indexOf('/');
  String hostPort = slash < 0 ? rest : rest.substring(0, slash);
  String prefix = slash < 0 ? "" : rest.substring(slash);
  while (prefix.endsWith("/")) prefix.remove(prefix.length() - 1);
  const int colon = hostPort.lastIndexOf(':');
  if (colon > 0 && hostPort.indexOf(']') < colon) {
    url.host = hostPort.substring(0, colon);
    url.port = static_cast<uint16_t>(hostPort.substring(colon + 1).toInt());
  } else {
    url.host = hostPort;
  }
  if (url.port == 0) url.port = https ? 443 : 80;
  url.path = prefix + endpoint;
  return url;
}

bool liveShouldStop()
{
  return !g_liveWanted.load() || g_state.load() == State::Requested || WiFi.status() != WL_CONNECTED;
}

// Waits for `n` bytes until `timeoutMs` passes; false on timeout, a closed connection or a stop.
bool waitFor(NetworkClient &client, size_t n, uint32_t timeoutMs, bool *stopped)
{
  const uint32_t start = millis();
  while (static_cast<size_t>(client.available()) < n) {
    if (liveShouldStop()) {
      *stopped = true;
      return false;
    }
    if (!client.connected() || millis() - start >= timeoutMs) return false;
    vTaskDelay(pdMS_TO_TICKS(LIVE_READ_STEP_MS));
  }
  return true;
}

bool readExact(NetworkClient &client, uint8_t *buf, size_t n, uint32_t timeoutMs, bool *stopped)
{
  // Bytes are read as they come (a long message arrives in several TLS records)
  size_t got = 0;
  const uint32_t start = millis();
  while (got < n) {
    const uint32_t spent = millis() - start;
    if (spent >= timeoutMs || !waitFor(client, 1, timeoutMs - spent, stopped)) return false;
    const int r = client.read(buf + got, n - got);
    if (r > 0) got += r;
  }
  return true;
}

// One line of the HTTP answer to the upgrade, without the CR LF
bool readLine(NetworkClient &client, String &line, bool *stopped)
{
  line = "";
  uint8_t c;
  while (line.length() < 512) {
    if (!readExact(client, &c, 1, TASKS_HTTP_TIMEOUT_MS, stopped)) return false;
    if (c == '\n') {
      if (line.endsWith("\r")) line.remove(line.length() - 1);
      return true;
    }
    line += static_cast<char>(c);
  }
  return false;
}

// A masked frame (clients must mask what they send). Control frames and our messages are small.
bool sendFrame(NetworkClient &client, uint8_t opcode, const uint8_t *data, size_t len)
{
  if (len > 125) return false;
  uint8_t frame[2 + 4 + 125];
  frame[0] = 0x80 | opcode;
  frame[1] = 0x80 | static_cast<uint8_t>(len);
  const uint32_t mask = esp_random();
  memcpy(frame + 2, &mask, 4);
  for (size_t i = 0; i < len; i++) frame[6 + i] = data[i] ^ frame[2 + (i & 3)];
  return client.write(frame, 6 + len) == 6 + len;
}

bool sendText(NetworkClient &client, const String &text)
{
  return sendFrame(client, 0x1, reinterpret_cast<const uint8_t *>(text.c_str()), text.length());
}

// Sec-WebSocket-Accept for our key: base64(SHA-1(key + GUID))
String expectedAccept(const char *key)
{
  String input = String(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  uint8_t digest[20];
  mbedtls_sha1(reinterpret_cast<const uint8_t *>(input.c_str()), input.length(), digest);
  unsigned char out[32];
  size_t outLen = 0;
  mbedtls_base64_encode(out, sizeof(out), &outLen, digest, sizeof(digest));
  return String(reinterpret_cast<const char *>(out), outLen);
}

// Sends the upgrade request and checks the answer. 101 on success; otherwise the HTTP
// code, or a negative value when there was no (valid) answer.
int handshake(NetworkClient &client, const Url &url, bool *stopped)
{
  uint8_t nonce[16];
  esp_fill_random(nonce, sizeof(nonce));
  unsigned char key[32];
  size_t keyLen = 0;
  mbedtls_base64_encode(key, sizeof(key), &keyLen, nonce, sizeof(nonce));
  key[keyLen] = '\0';
  const char *keyText = reinterpret_cast<const char *>(key);

  const bool defaultPort = url.port == (isHttps() ? 443 : 80);
  String request = "GET " + url.path + " HTTP/1.1\r\n";
  request += "Host: " + url.host + (defaultPort ? "" : ":" + String(url.port)) + "\r\n";
  request += "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n";
  request += String("Sec-WebSocket-Key: ") + keyText + "\r\n";
  request += String("X-Token: ") + TASKS_TOKEN + "\r\n";
  request += String("X-Board-Id: ") + g_boardId + "\r\n";
  request += String("User-Agent: ") + USER_AGENT + "\r\n\r\n";
  if (client.print(request) != request.length()) return -1;

  String line;
  if (!readLine(client, line, stopped) || !line.startsWith("HTTP/1.")) return -1;
  const int code = line.substring(9, 12).toInt();
  const String expected = expectedAccept(keyText);
  bool acceptOk = false;
  while (readLine(client, line, stopped)) {
    if (line.isEmpty()) return code != 101 ? code : (acceptOk ? 101 : -2);
    const int colon = line.indexOf(':');
    if (colon < 0) continue;
    String name = line.substring(0, colon);
    name.trim();
    if (name.equalsIgnoreCase("Sec-WebSocket-Accept")) {
      String value = line.substring(colon + 1);
      value.trim();
      acceptOk = value == expected;
    }
  }
  return -1;
}

// A list arrived: hand it to the sketch (tasksFetchPoll picks it up) and confirm it
void deliverList(NetworkClient &client, String &body)
{
  // Header: v2 <server time> <hash> <pending>: the hash is the third field
  char hash[17] = "";
  const int t1 = body.indexOf('\t');
  const int t2 = t1 < 0 ? -1 : body.indexOf('\t', t1 + 1);
  const int t3 = t2 < 0 ? -1 : body.indexOf('\t', t2 + 1);
  const int nl = body.indexOf('\n');
  const int end = t3 > t2 && (nl < 0 || t3 < nl) ? t3 : nl;
  if (t2 > 0 && end > t2 + 1) strlcpy(hash, body.substring(t2 + 1, end).c_str(), sizeof(hash));

  xSemaphoreTake(g_liveMutex, portMAX_DELAY);
  g_liveBody = std::move(body);
  g_liveHasBody = true;
  if (hash[0] != '\0') strlcpy(g_liveHash, hash, sizeof(g_liveHash));
  xSemaphoreGive(g_liveMutex);
  if (hash[0] != '\0') sendText(client, String("got ") + hash);
}

// Reads messages until the connection ends. True when it ended because of a stop.
bool liveLoop(NetworkClient &client)
{
  bool stopped = false;
  const uint32_t idleMs = TASKS_WS_PING_TIMEOUT_SEC * 1000UL;
  for (;;) {
    uint8_t head[2];
    // Silence for longer than the pings allow: the connection is gone
    if (!readExact(client, head, 2, idleMs, &stopped)) return stopped;
    const uint8_t opcode = head[0] & 0x0F;
    const bool fin = head[0] & 0x80;
    uint64_t len = head[1] & 0x7F;
    if (head[1] & 0x80) return false;  // The server must not mask
    if (len == 126) {
      uint8_t ext[2];
      if (!readExact(client, ext, 2, TASKS_HTTP_TIMEOUT_MS, &stopped)) return stopped;
      len = (ext[0] << 8) | ext[1];
    } else if (len == 127) {
      uint8_t ext[8];
      if (!readExact(client, ext, 8, TASKS_HTTP_TIMEOUT_MS, &stopped)) return stopped;
      len = 0;
      for (uint8_t b : ext) len = (len << 8) | b;
    }
    if (len > MAX_BODY_BYTES || !fin) {
      Serial.println("[tasks] Live: unexpected message from the server, reconnecting");
      return false;
    }

    std::unique_ptr<uint8_t[]> data(new (std::nothrow) uint8_t[len + 1]);
    if (!data) return false;
    if (len > 0 && !readExact(client, data.get(), len, TASKS_HTTP_TIMEOUT_MS, &stopped)) return stopped;
    data[len] = '\0';
    g_liveFrames.fetch_add(1);

    if (opcode == 0x9) {  // Ping
      sendFrame(client, 0xA, data.get(), len);
    } else if (opcode == 0x8) {  // Close
      sendFrame(client, 0x8, data.get(), len < 2 ? len : 2);
      return false;
    } else if (opcode == 0x1) {
      String text(reinterpret_cast<const char *>(data.get()));
      if (text.startsWith("v2\t")) deliverList(client, text);
      // "ok": the board holds the current list (the frame count already says the server is there)
    }
  }
}

LiveEnd runLive(NetworkClient &client)
{
  const Url url = parseUrl(LIVE_ENDPOINT);
  if (!client.connect(url.host.c_str(), url.port, TASKS_HTTP_TIMEOUT_MS)) {
    Serial.printf("[tasks] Live: cannot reach %s:%u\n", url.host.c_str(), url.port);
    return LiveEnd::Failed;
  }
  bool stopped = false;
  const int code = handshake(client, url, &stopped);
  if (code != 101) {
    client.stop();
    if (stopped) return LiveEnd::Stopped;
    if (code == 400 || code == 404 || code == 405 || code == 426) {
      Serial.printf("[tasks] Live: the server answered %d, it has no live updates: polling instead\n", code);
      return LiveEnd::Unsupported;
    }
    if (code < 0) Serial.println("[tasks] Live: no valid answer to the upgrade");
    else Serial.printf("[tasks] Live: the server answered %d%s\n", code, hint(code));
    return LiveEnd::Failed;
  }

  xSemaphoreTake(g_liveMutex, portMAX_DELAY);
  const String hello = String("hash ") + (g_liveHash[0] ? g_liveHash : "-");
  xSemaphoreGive(g_liveMutex);
  if (!sendText(client, hello)) {
    client.stop();
    return LiveEnd::Lost;
  }
  g_liveConnected.store(true);
  g_liveRetryMs = LIVE_RETRY_FIRST_MS;
  g_liveFrames.fetch_add(1);  // The upgrade was an answer from the server
  Serial.println("[tasks] Live: connected, changes arrive at once");

  const bool wasStopped = liveLoop(client);
  if (wasStopped) {
    const uint8_t goingAway[2] = {0x03, 0xE9};  // 1001
    sendFrame(client, 0x8, goingAway, 2);
  }
  client.stop();
  g_liveConnected.store(false);
  if (!wasStopped) Serial.println("[tasks] Live: connection lost, reconnecting");
  return wasStopped ? LiveEnd::Stopped : LiveEnd::Lost;
}

LiveEnd liveOnce()
{
  if (isHttps()) {
    NetworkClientSecure client;
    client.useBuiltinCACertBundle();
    client.setHandshakeTimeout((TASKS_HTTP_TIMEOUT_MS + 999) / 1000);
    return runLive(client);
  }
  NetworkClient client;
  return runLive(client);
}

bool liveRefused()
{
  const uint32_t at = g_liveRefusedAtMs.load();
  return at != 0 && millis() - at < LIVE_UNSUPPORTED_RETRY_MS;
}

// ---------------------------------------------------------------------------
//  The download task
// ---------------------------------------------------------------------------
// Sleeps until woken (a download requested, live started or stopped). While live is
// wanted it keeps the connection up, reconnecting after a growing wait; a requested
// download goes first.
void worker(void *)
{
  for (;;) {
    const bool live = g_liveWanted.load() && !liveRefused();
    ulTaskNotifyTake(pdTRUE, live ? pdMS_TO_TICKS(g_liveRetryMs) : portMAX_DELAY);

    if (g_state.load() == State::Requested) {
      g_state.store(State::Running);
      downloadOnce();
      g_state.store(State::Done);
      continue;
    }
    if (!g_liveWanted.load() || liveRefused() || WiFi.status() != WL_CONNECTED) continue;

    switch (liveOnce()) {
      case LiveEnd::Stopped:  // Started again with a notify: the wait above ends at once
      case LiveEnd::Lost:     // g_liveRetryMs was reset when it connected
        break;
      case LiveEnd::Failed:
        g_liveRetryMs = std::min<uint32_t>(g_liveRetryMs * 2, TASKS_WS_RECONNECT_MAX_SEC * 1000UL);
        break;
      case LiveEnd::Unsupported:
        g_liveRefusedAtMs.store(millis() | 1);
        break;
    }
  }
}

// Turns the body of a list (downloaded or received live) into `tasks`
TasksFetch applyBody(const String &body, TaskList &tasks, time_t now)
{
  g_lastContact = now;
  if (g_serverTime) {
    const time_t serverNow = peekPcNow(body.c_str());
    if (serverNow > 0) g_serverTime(serverNow);
  }
  const int count = tasks.update(body.c_str(), now);
  if (count < 0) {
    Serial.println("[tasks] Malformed answer from the server");
    return TasksFetch::Failed;
  }
  Serial.printf("[tasks] Received %d tasks (%d pending on the server)\n", count, tasks.total());
  if (tasks.dropped() > 0) {
    Serial.printf("[tasks] %d more tasks left out (TASKS_MAX_ITEMS = %d)\n", tasks.dropped(), TASKS_MAX_ITEMS);
  }
  return TasksFetch::Updated;
}

}  // namespace

void tasksClientBegin(ServerTimeHook serverTime)
{
  g_serverTime = serverTime;
  if (!TASKS_ENABLED || g_worker) return;
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(g_boardId, sizeof(g_boardId), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  g_liveMutex = xSemaphoreCreateMutex();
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
  if (!g_worker) return TasksFetch::None;

  // A list received live
  if (g_liveMutex && xSemaphoreTake(g_liveMutex, 0) == pdTRUE) {
    String body;
    const bool has = g_liveHasBody;
    if (has) {
      body = std::move(g_liveBody);
      g_liveBody = "";
      g_liveHasBody = false;
    }
    xSemaphoreGive(g_liveMutex);
    if (has) {
      g_seenFrames = g_liveFrames.load();
      return applyBody(body, tasks, now);
    }
  }
  // Pings and "ok" from the live connection: the server is there and the list is current
  const uint32_t frames = g_liveFrames.load();
  if (frames != g_seenFrames) {
    g_seenFrames = frames;
    g_lastContact = now;
    tasks.markChecked(now);
  }

  if (g_state.load() != State::Done) return TasksFetch::None;

  TasksFetch result = TasksFetch::Failed;
  if (g_code == HTTP_CODE_NOT_MODIFIED) {
    g_lastContact = now;
    tasks.markChecked(now);
    result = TasksFetch::Unchanged;
  } else if (g_code == HTTP_CODE_OK) {
    result = applyBody(g_body, tasks, now);
  } else if (g_code < 0) {
    Serial.printf("[tasks] Server unreachable: %s\n", HTTPClient::errorToString(g_code).c_str());
  } else {
    Serial.printf("[tasks] Server answered %d%s\n", g_code, hint(g_code));
  }

  g_body = "";  // Free it now: the next download fills it again
  g_state.store(State::Idle);
  return result;
}

void tasksLiveStart(const TaskList &tasks, time_t now)
{
  if (!TASKS_ENABLED || !TASKS_LIVE || !g_worker || g_liveWanted.load()) return;
  if (isHttps()) ensureSystemClock(now);
  xSemaphoreTake(g_liveMutex, portMAX_DELAY);
  strlcpy(g_liveHash, tasks.hash(), sizeof(g_liveHash));
  xSemaphoreGive(g_liveMutex);
  g_liveWanted.store(true);
  xTaskNotifyGive(g_worker);
}

void tasksLiveStop()
{
  if (!g_worker || !g_liveWanted.load()) return;
  g_liveWanted.store(false);
  xTaskNotifyGive(g_worker);
}

bool tasksLiveConnected()
{
  return g_liveConnected.load();
}

bool tasksLiveUnsupported()
{
  return !TASKS_LIVE || liveRefused();
}

time_t tasksClientLastContact()
{
  return g_lastContact;
}
