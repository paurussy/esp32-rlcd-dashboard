# PC program: calendar bridge

A small Python program that runs on your Windows PC and pushes today's Outlook
(Teams) meetings to the board over the local network. It is optional: it is turned on
by `CALENDAR_TOKEN` in the firmware's `secrets.h`, and the board ignores the
calendar when the token is missing.

| Program | What it does | Board token | Details |
| ------- | ------------ | ----------- | ------- |
| [`calendar_bridge`](calendar_bridge/README.md) | Reads today's Outlook (Teams) meetings and pushes them to the calendar screen | `CALENDAR_TOKEN` | `python -m calendar_bridge` |

> **Looking for the task list?** It is no longer a PC program: it is the
> [tasks server](../server/README.md), a Docker container that can run on any
> server (or on a PC). The board downloads the tasks from it, so it can live on the
> internet. If you used the old `tasks_server` on this PC, run `install_tasks.ps1`
> again: it removes its scheduled task. To keep your tasks, see
> [Migrating from the PC version](../server/README.md#migrating-from-the-pc-version).

```
pc/
├── config.example.ini    # Copy to config.ini (git-ignored): host, token, settings
├── requirements.txt
├── install_tasks.ps1     # Registers the calendar bridge as Windows scheduled tasks
├── rlcd/                 # Pushing to the board and its WiFi windows, config, logging
└── calendar_bridge/      # Outlook -> board
```

Everything runs from this folder (`python -m calendar_bridge`), and `config.ini`,
`logs/` and `data/` live here too; none of them is committed.

## How the board is reached

To save power the board keeps WiFi off and only listens in a window that opens at
minute :59, :14, :29 and :44 and closes at :01, :16, :31 and :46 (`WIFI_WINDOW_*`
in the firmware's `config.h`; the board reports them in `GET /status` and
`rlcd/board.py` remembers them). The bridge pushes inside it: it retries every
`retry_every_s` until the board answers or the window is about to close. The board
switches WiFi off once it has received the calendar, so run by hand outside a window
it tries once and the board will most likely not answer.

With the board's power saving off (`POWER_SAVING = false` in `config.h`,
`power_saving = false` in `[esp32]` of `config.ini`) there are no windows: the
board keeps WiFi on 24/7 and the bridge checks every minute, at any hour, pushing
only when something changed (the board reports a hash of what it holds in
`GET /status`). At sign-in (usually when the PC is switched on, maybe together with
the board) the "RLCD calendar full sync" task (`calendar_bridge --once --resync`)
pushes everything; until the board answers the every-minute task keeps trying. Run
`install_tasks.ps1` again after changing it.

## Setup

1. Set the token in the firmware's `secrets.h` and flash the board:
   ```c
   #define CALENDAR_TOKEN "some-long-random-string"
   ```
   Leave it out to turn the calendar off.
2. Install Python 3.11+ and the dependencies. Use `python -m pip` so they go into
   the same Python that runs the program (a bare `pip` may belong to another one):
   ```powershell
   python -m pip install -r requirements.txt
   ```
3. Copy `config.example.ini` to `config.ini` and set the same token in `[esp32] token`.
   `host` defaults to `rlcd-dashboard.local`. If mDNS doesn't resolve on your network,
   use the board's IP instead; the dashboard footer shows it.
4. Try it once (see its [README](calendar_bridge/README.md)), then schedule it:
   ```powershell
   powershell -ExecutionPolicy Bypass -File install_tasks.ps1
   ```
   It installs "RLCD Teams calendar bridge" (every 15 minutes, aligned with the
   board's WiFi windows, or every minute with power saving off). It runs hidden and
   only while you are signed in. Errors go to `logs/`. To remove it:
   ```powershell
   Unregister-ScheduledTask -TaskName "RLCD Teams calendar bridge"
   Unregister-ScheduledTask -TaskName "RLCD calendar full sync"
   ```

## Troubleshooting

- **`401 bad token`**: the token in `config.ini` doesn't match the one in `secrets.h`.
- **`Could not reach the board`**: the PC and the board must be on the same network,
  the firmware must have `CALENDAR_TOKEN`, the push must happen inside the board's
  WiFi window (see above), and a work VPN can block local traffic. If
  `rlcd-dashboard.local` doesn't resolve in time, set `host` to the board's IP
  (give it a DHCP reservation in the router).
- **`... is missing for <python>`**: the dependencies are installed in another
  Python. Run `python -m pip install -r requirements.txt`; `install_tasks.ps1`
  checks this too.
