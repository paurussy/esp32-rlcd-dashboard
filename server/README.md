# Tasks server

A small web page, behind a password login, to keep a list of pending tasks, and
the endpoint the board's tasks screen downloads them from. It runs as a Docker container on any machine:
a home server published on the internet through a Cloudflare Tunnel (the setup
described here), a VPS, or a PC on the same network as the board.

- [How it works](#how-it-works)
- [Quick start](#quick-start)
- [Settings](#settings)
- [Publishing it with Cloudflare Tunnel](#publishing-it-with-cloudflare-tunnel)
- [Pointing the board at it](#pointing-the-board-at-it)
- [Using the page](#using-the-page)
- [API](#api)
- [Security](#security)
- [Backups, updates and migration](#backups-updates-and-migration)
- [Running without Docker](#running-without-docker)
- [Troubleshooting](#troubleshooting)

## How it works

```
 phone / PC browser ──HTTPS + WebSocket──┐
                                        ▼
                               Cloudflare (TLS, WAF)
                                        │  Cloudflare Tunnel (outbound only: no open ports)
 ┌─ Docker host ────────────────────────┼──────────────────────┐
 │                             cloudflared ──HTTP──► tasks:8765 │  tasks.json in a volume
 └──────────────────────────────────────────────────▲──────────┘
                                                    │
   ESP32 board(s) ──WebSocket /api/board/ws (kept open), or HTTPS GET /api/board/tasks
```

The server never connects to the board: **the board opens the connection**. That is
what lets the server live on the internet while the board sits behind a home router
(NAT), and it works the same with the server on the local network.

- **Power saving off** (`POWER_SAVING = false` in `config.h`): the board keeps a
  WebSocket open to the server (`TASKS_LIVE`). A change on the page reaches it
  within a second, and the page shows at once that it got there.
- **Power saving on**: the board only switches WiFi on in short windows (every
  15 min, during the active hours, see `WIFI_WINDOW_*` in `config.h`) and downloads
  the tasks once in each of them. Changes reach it in the next window.

The page keeps a WebSocket open too: a change made on another phone or PC shows up
at once, and so does every board connecting, leaving or confirming a new list.

Each download carries the hash of the list the board holds (`If-None-Match`). When
nothing changed the server answers `304 Not Modified` with no body. The page shows
whether the boards hold the latest list, when they were last heard from and how many
are connected (each board sends its MAC address in `X-Board-Id`, so several boards
can show the same list).

Sync is one way, server → board: the board only displays the tasks; adding,
finishing and deleting them is done on the page.

```
server/
├── Dockerfile
├── compose.yaml          # tasks + cloudflared
├── .env.example          # Copy to .env (git-ignored)
└── tasks_server/         # Python standard library only: no dependencies
    ├── cli.py            # Entry point: settings, HTTP server
    ├── settings.py       # Environment variables
    ├── auth.py           # Password and login sessions (signed cookie)
    ├── web.py            # Login, the page, its JSON API and the board's endpoints
    ├── hub.py            # Live updates: the open WebSockets, broadcasts and pings
    ├── websocket.py      # Minimal WebSocket (RFC 6455) on top of http.server
    ├── store.py          # The tasks (tasks.json, atomic writes, .bak)
    ├── board_format.py   # The text body the board downloads
    ├── board_status.py   # Each board's last word (shown on the page)
    └── static/           # index.html (the page), login.html
```

The server uses Python's built-in `http.server` on purpose: no dependencies to keep
up to date, and it is plenty for one person's task list behind Cloudflare. It is not
meant to face heavy traffic directly.

## Quick start

Requirements: Docker with the Compose plugin, on a machine that stays on.

```sh
git clone https://github.com/paurussy/esp32-rlcd-dashboard.git
cd esp32-rlcd-dashboard/server
cp .env.example .env
# Edit .env: the board token, the page password, your host name and the tunnel token
docker compose up -d --build
docker compose ps        # "tasks" should become healthy
docker compose logs -f   # Ctrl+C to stop following
```

Generate the board token (and the password, if you let a password manager keep
it) with:

```sh
python3 -c "import secrets; print(secrets.token_urlsafe(32))"
```

Docker Compose expands `$` in `.env`: avoid it in values, or write it as `$$`.

To try it before setting up Cloudflare, start only the server and open
`http://localhost:8765` on the Docker host (it is bound to `127.0.0.1` only):

```sh
docker compose up -d --build tasks
```

## Settings

All settings are environment variables, set in `.env` (read by `compose.yaml`).

| Variable | Default | Description |
| -------- | ------- | ----------- |
| `TASKS_BOARD_TOKEN` | *(required)* | The board's token. Same value as `TASKS_TOKEN` in the firmware's `secrets.h`. |
| `TASKS_WEB_PASSWORD` | *(required)* | Password of the page's login. At least 12 characters, different from the board's token. Changing it logs out every browser. |
| `TASKS_SESSION_DAYS` | `30` | How long a login lasts before the page asks for the password again (1-365). |
| `TASKS_ALLOWED_HOSTS` | `localhost` | Host names the page is opened with, comma separated (e.g. `tasks.example.com`). Requests for other names are refused (DNS rebinding protection). IP addresses, `localhost` and `127.0.0.1` are always allowed. |
| `CLOUDFLARE_TUNNEL_TOKEN` | *(empty)* | Token of your Cloudflare Tunnel (only read by the `cloudflared` service). |
| `TASKS_TRUST_PROXY` | `1` in compose | Trust the proxy's headers: the client IP from `CF-Connecting-IP` / `X-Forwarded-For` (logs and the rate limit) and HTTPS from `X-Forwarded-Proto` (the session cookie is then marked `Secure`). Keep it on behind Cloudflare; turn it off if the port is reachable without a proxy. |
| `TASKS_BOARD_SEEN_MIN` | `20` | The page warns "Board not seen" after this many minutes without a request from the board. With power saving on the board asks every 15 min and not at night: expect the warning outside its active hours. |
| `TASKS_LOG_LEVEL` | `INFO` | `DEBUG` logs every request. |
| `TASKS_HOST_PORT` | `8765` | Port on the host's `127.0.0.1`. |
| `CLOUDFLARED_VERSION` | pinned | Tag of the `cloudflare/cloudflared` image. |
| `TASKS_ALLOW_NO_WEB_PASSWORD` | *(unset)* | `1` starts the server without `TASKS_WEB_PASSWORD`: no login at all. Only for local tests. |

Inside the container the data lives in `/data` (`TASKS_DATA_DIR`), a named volume
(`rlcd-tasks_tasks-data`): `tasks.json`, its backup and `session.key` (the secret
that signs the login cookies). The server listens on port 8765 (`TASKS_PORT`).

## Publishing it with Cloudflare Tunnel

The tunnel is an outbound connection from `cloudflared` to Cloudflare: no port is
opened on your router, and Cloudflare provides the HTTPS certificate. You need a
domain on Cloudflare (free plan is enough). Below, `tasks.example.com` stands for
your host name.

1. **Create the tunnel.** In the Cloudflare dashboard: *Zero Trust → Networks →
   Tunnels → Create a tunnel → Cloudflared*. Name it, choose *Docker* and copy the
   token from the command it shows (the long string after `--token`) into `.env`
   as `CLOUDFLARE_TUNNEL_TOKEN`.
2. **Route the host name.** In the tunnel's *Public hostname* tab add
   `tasks.example.com` with service **`HTTP`** → **`tasks:8765`** (the name of the
   service in `compose.yaml`; both containers share the compose network).
3. **Set `TASKS_ALLOWED_HOSTS=tasks.example.com`** in `.env` and start everything:
   `docker compose up -d`. The tunnel shows as *Healthy* in the dashboard.
4. **Let the board through the bot protection (important).** The board is not a
   browser: if Cloudflare answers it with a challenge page, it never gets the tasks
   (its serial log shows `Server answered 403`). In *Security → WAF → Custom rules*
   create a rule:
   - *If*: `URI Path` `starts with` `/api/board/` (and `Hostname` `equals`
     `tasks.example.com`)
   - *Then*: **Skip**, with *All Super Bot Fight Mode rules* and the managed rules
     ticked (on the free plan, Bot Fight Mode cannot be skipped by a rule: leave it
     off for the zone, *Security → Bots*).

   The endpoint is still protected by the board's token and the server's rate limit.
   The rule also covers the board's WebSocket (`/api/board/ws`). Cloudflare Tunnels
   carry WebSockets with no setting to change; the server pings every 25 s, so
   Cloudflare's 100 s idle limit never closes them.
5. **Optional: Cloudflare Access in front of the page.** *Zero Trust → Access →
   Applications → Self-hosted* for `tasks.example.com`, with an *Allow* policy for
   your email, plus a second application (or a *Bypass* policy) for the path
   `tasks.example.com/api/board/` so the board is not sent to the login page. The
   page's own password login keeps working behind it (two locks).
6. **Optional: a rate limiting rule** (*Security → WAF → Rate limiting rules*) on
   `/api/`, e.g. 60 requests per minute per IP.

Using your own reverse proxy (nginx, Traefik, Caddy) instead: start only the
`tasks` service, publish its port to the proxy and forward `Host` unchanged. The
proxy must not cache `/api/board/tasks` (the server sends `Cache-Control:
no-store`), must pass WebSocket upgrades on `/ws` and `/api/board/ws` (nginx:
`proxy_http_version 1.1` and the `Upgrade` / `Connection` headers) and must not cut
idle connections before 75 s.

## Pointing the board at it

In the firmware's `secrets.h` (copy of `secrets.example.h`):

```c
#define TASKS_URL   "https://tasks.example.com"   // or "http://192.168.1.20:8765" on the LAN
#define TASKS_TOKEN "the value of TASKS_BOARD_TOKEN"
```

Both turn the tasks screen on; leave either out to disable it. Flash the board and
watch the serial monitor: `[tasks] Received 3 tasks` on the first download, then
`[tasks] Live: connected, changes arrive at once` (power saving off) and a new
`Received` line each time the list changes. HTTPS adds about 180 KB to the
firmware: use the *16M Flash (3MB APP/9.9MB FATFS)* partition scheme (see the main
[README](../README.md#getting-started)).

The certificate is checked against the public root CAs bundled with the ESP32
Arduino core, so it keeps working when Cloudflare renews or changes the issuer of
its certificates.

## Using the page

Open `https://tasks.example.com` (or `http://localhost:8765` on the Docker host) and
log in with `TASKS_WEB_PASSWORD`. The login lasts `TASKS_SESSION_DAYS` (30 days) in
that browser; **Log out** (top right) ends it. Each task has a text and a priority:

- Drag the handle on the left of a task (or focus it and press the up / down
  arrows) to reorder them: the board keeps exactly that order. New tasks go at the
  end. The flag only marks a task as high priority (a bar on the board), it does
  not move it. The board shows up to 20 tasks (`TASKS_MAX_ITEMS`); the page marks
  the ones that don't fit yet.
- Click a task to open its details: edit the title, add a description (stays on
  the server, it is not sent to the board) and see when it was created and, if
  done, the day it was marked as done.
- Marking a task as done, moving it back to pending, deleting it and "Clear all"
  ask for confirmation first (and can still be undone from the message after).
- The line at the top tells whether the boards hold the latest list and how many are
  connected ("On the board · checked just now · 2 boards connected"), whether a
  change is still on its way ("1 of 2 boards up to date", or with power saving
  "Changes reach the board on its next check"), or whether no board has been heard
  from for a while. Changes made on other devices show up without reloading; if the
  live connection drops the line says "reconnecting…" and the page reloads every
  15 s until it is back.
- **Export** downloads every task (pending and done) as a JSON file, in the same
  layout as `tasks.json`. **Import** loads such a file and asks what to do:
  **Merge** adds the imported tasks after the current ones, skipping those already
  there with the same text and state; **Replace** swaps the whole list. Either one
  can be undone from the message that follows, and the previous file is kept as
  `tasks.json.bak` anyway (a damaged `tasks.json` is put aside and the backup
  loaded, instead of refusing to start).

On the board's tasks screen (KEY switches screens), **BOOT** selects the next task,
which scrolls the list when there are more than fit.

## API

All bodies are UTF-8. Every response carries `Cache-Control: no-store`.

### For the board

`GET /api/board/tasks` with the header `X-Token: <TASKS_BOARD_TOKEN>`.

- `200 OK`, `Content-Type: text/plain`, `ETag: "<hash>"`. The body is tab separated,
  one record per line (format defined in [`src/model/tasks.h`](../src/model/tasks.h)
  and [`push_body.h`](../src/model/push_body.h)):
  ```
  v2  <server time, epoch s>  <hash>  <pending tasks on the server>
  <id>  <high priority 0|1>  <text, at most 63 bytes>
  ```
  At most 20 tasks, in display order. The board may set its clock from the server
  time when it has no other source (NTP not reachable and the RTC lost power).
- `304 Not Modified` when `If-None-Match` carries the current `ETag`.
- `401` wrong token, `429` too many wrong tokens from that IP (wait a minute).

Optional `X-Board-Id: <MAC address in hex>` tells boards apart on the page (without
it, by IP and `User-Agent`).

`GET /api/board/ws` (WebSocket upgrade) with the same headers keeps the board up to
date live. Text messages:

| From | Message | Meaning |
| ---- | ------- | ------- |
| board | `hash <hash>` | Right after connecting: the list it holds (`-` for none) |
| server | `ok` | It holds the current list |
| server | the body above | A new list: right after `hash` if it differs, then on every change of what the board shows |
| board | `got <hash>` | After each list: the page counts it as up to date |

The server pings every 25 s and drops a connection silent for 75 s. At most 10
boards and 50 pages are connected at once.

```sh
curl -i -H "X-Token: $TASKS_BOARD_TOKEN" https://tasks.example.com/api/board/tasks
curl -i -H "X-Token: $TASKS_BOARD_TOKEN" -H 'If-None-Match: "<etag from above>"' \
  https://tasks.example.com/api/board/tasks          # -> 304
```

### Login

| Method and path | Body | Answer |
| --------------- | ---- | ------ |
| `GET /login` | | The login form (`303` to `/` when already logged in) |
| `POST /login` | `password=...` (`application/x-www-form-urlencoded`) | `303` to `/` with the session cookie, or the form again with `401` |
| `POST /logout` | | `303` to `/login`, cookie cleared |

`GET /` without a session redirects to `/login`.

### For the page

Need the session cookie (`401 {"error": "not logged in"}` without it). Requests with
a body must be `Content-Type: application/json`.

| Method and path | Body | Answer |
| --------------- | ---- | ------ |
| `GET /api/tasks` | | `{"tasks": [...], "updated_at", "revision", "board": {"last_seen", "up_to_date", "missing", "count", "connected", "current", "boards": [...]}}` |
| `GET /ws` | WebSocket upgrade (`Origin` required) | JSON messages: `{"type": "tasks", ...}` (same fields as `GET /api/tasks`) on connecting and after every change, `{"type": "board", "board"}` when a board connects, leaves or reports; closed with `4401` when the session expires |
| `POST /api/tasks` | `{"text", "high"?, "description"?}` | The new task (added at the end) |
| `POST /api/tasks/order` | `{"ids": [...]}` (every pending task, once) | `{"ok": true}` |
| `PATCH /api/tasks/<id>` | Any of `text`, `description`, `high`, `done` | The task |
| `DELETE /api/tasks/<id>` | | The deleted task, with its `position` (for an undo) |
| `GET /api/export` | | Every task, as a file to download |
| `POST /api/import` | `{"mode": "replace" \| "merge", "data": <an export>}` | Counts |

### Other

`GET /healthz` → `200 ok`, without a login (used by the Docker health check).

## Security

The page is on the internet, so:

- **A password login for the page.** Nothing but the login form and `/healthz` is
  served without it: not the page, not the API. The password is compared in
  constant time and never stored by the browser's scripts.
- **Session cookie**: signed with HMAC-SHA256, `HttpOnly` (scripts cannot read it),
  `SameSite=Strict` (other sites cannot use it) and `Secure` over HTTPS. The
  signing key is a random secret in `/data/session.key` mixed with the password:
  nobody can forge a session without both. To log out every browser at once,
  change the password (or delete `session.key`) and restart.
- **A separate token for the board.** It only gives read access to the pending
  tasks' texts, on `/api/board/*`. The server refuses to start without the token
  or the password, or with both equal. Use a long random token (see
  [Quick start](#quick-start)).
- **Wrong passwords and tokens are rate limited**: after 10 failures in a minute an
  IP gets `429` for a minute. Behind Cloudflare the IP is the visitor's
  (`TASKS_TRUST_PROXY`).
- **Browser protections**: changes must be JSON (other sites cannot send it
  without a CORS preflight, never granted), the `Origin` must match (also on the
  login, and it is required on the page's WebSocket, which CORS does not protect), unknown host names are refused, and the pages are sent with a Content
  Security Policy, `X-Frame-Options: DENY` and `Referrer-Policy: no-referrer`.
- **Container hardening**: runs as an unprivileged user, read-only root file
  system, all capabilities dropped, `no-new-privileges`; only `/data` is writable.
  The tunnel token is only given to the `cloudflared` container.
- **What the server stores**: the tasks (with their descriptions) in
  `/data/tasks.json`, in clear text, and the session key. No sessions, no
  passwords. Nothing about the boards but their last request and MAC address, in
  memory.
- For more, put Cloudflare Access in front of the page
  ([step 5](#publishing-it-with-cloudflare-tunnel)).

Found a vulnerability? Please report it privately (GitHub → *Security* → *Report a
vulnerability*) rather than in a public issue.

## Backups, updates and migration

**Backup.** The page's **Export** is the simplest. To copy the volume itself:

```sh
docker run --rm -v rlcd-tasks_tasks-data:/data -v "$PWD":/backup alpine \
  cp /data/tasks.json /backup/tasks-backup.json
```

**Restore**: **Import** → **Replace** on the page, or copy a file back into the
volume while the server is stopped:

```sh
docker compose stop tasks
docker run --rm -v rlcd-tasks_tasks-data:/data -v "$PWD":/backup alpine \
  sh -c 'cp /backup/tasks-backup.json /data/tasks.json && chown 10001:10001 /data/tasks.json'
docker compose start tasks
```

**Update**:

```sh
git pull
docker compose up -d --build
```

The tasks survive: they are in the volume, not in the image.

### Migrating from the PC version

Earlier versions ran the task server on a Windows PC (`pc/tasks_server`), which
pushed the tasks to the board. To move:

1. Open the old page and **Export** (or take `pc/data/tasks.json`).
2. Set up this server, open its page and **Import** → **Replace** with that file.
   The task ids are kept, so the board keeps its selection.
3. Flash the board with the new firmware and `TASKS_URL` in `secrets.h` (the old
   firmware waited for pushes and never asks for the tasks).
4. On the PC, run `pc/install_tasks.ps1` again: it removes the old "RLCD tasks
   server" scheduled task. The `[tasks]` section of `pc/config.ini` is no longer used.

## Running without Docker

For development, or to run it on a PC of the same network as the board. Python
3.11+, no dependencies:

```sh
cd server
TASKS_BOARD_TOKEN=dev-board TASKS_WEB_PASSWORD=dev-page-password TASKS_DATA_DIR=./data \
  python -m tasks_server --debug
```

On Windows PowerShell:

```powershell
cd server
$env:TASKS_BOARD_TOKEN = "dev-board"; $env:TASKS_WEB_PASSWORD = "dev-page-password"; $env:TASKS_DATA_DIR = ".\data"
python -m tasks_server --debug
```

It listens on all interfaces, port 8765. To reach it from the board, use
`http://<this machine's IP>:8765` as `TASKS_URL` and add the machine's name to
`TASKS_ALLOWED_HOSTS` if you open the page by name.

## Troubleshooting

| Symptom | Cause and fix |
| ------- | ------------- |
| Container exits at once | Read `docker compose logs tasks`: a required setting is missing or invalid (the board token and a password of 12+ characters are required and must differ). |
| Page says `unknown host name` | Add the name you open it with to `TASKS_ALLOWED_HOSTS` and `docker compose up -d`. |
| "Wrong password" | Check `TASKS_WEB_PASSWORD` in `.env` (and `$` written as `$$`), then `docker compose up -d`. After 10 tries wait a minute (`429`). |
| Logged out after every reload | The browser drops the cookie: over plain HTTP from another machine with `TASKS_TRUST_PROXY=1` and a proxy that says HTTPS, or blocked cookies. Open the page through its HTTPS address. |
| Tunnel *Down* / 502 from Cloudflare | `docker compose logs cloudflared`. Check `CLOUDFLARE_TUNNEL_TOKEN` and that the public hostname points to `http://tasks:8765`. |
| Board: `Server answered 401` | `TASKS_TOKEN` in `secrets.h` differs from `TASKS_BOARD_TOKEN`. |
| Board: `Server answered 403` | Cloudflare's bot protection answered instead of the server: add the WAF skip rule ([step 4](#publishing-it-with-cloudflare-tunnel)) or a Bypass in Access. |
| Board: `Server unreachable: connection refused / ... failed` | Wrong `TASKS_URL`, no internet on the board's WiFi, or (HTTPS) the board's clock is far off: it needs NTP or a kept RTC to check the certificate. |
| Board: `Live: the server answered 404 ...` | The server is older than the firmware: update it. Meanwhile the board downloads every minute. |
| Page: "reconnecting…" that never ends | A proxy in front of the server does not pass WebSockets (see [your own reverse proxy](#publishing-it-with-cloudflare-tunnel)). The page still reloads every 15 s. |
| Page: "Board not seen since ..." | The board is off, out of WiFi, or (power saving on) outside its active hours. Its screen shows "Server offline since ..." when the problem is on the other side. |
