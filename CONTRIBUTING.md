# Contributing

Thanks for your interest in improving ESP32 RLCD Dashboard! Bug reports, ideas,
documentation fixes and pull requests are all welcome.

## Ways to contribute

- **Report a bug** or **suggest a feature** by opening an
  [issue](../../issues). Check first that it hasn't been reported already.
- **Fix something or add a feature** with a pull request (see below).
- **Improve the docs**: README, `pc/README.md`, `server/README.md` and the per-program READMEs.

For anything bigger than a small fix, please open an issue first so we can agree
on the approach before you spend time on it.

## Reporting bugs

Include as much of this as you can:

- What you expected and what happened instead
- Firmware: commit or release, board (Waveshare ESP32-S3-RLCD-4.2), `esp32`
  core version and the Arduino IDE / `arduino-cli` settings you used
- For the calendar bridge: Windows version, Python version, Outlook flavour
  (classic or new) and the command you ran
- For the tasks server: how you run it (Docker Compose version, or Python
  version), the proxy in front of it (Cloudflare Tunnel, nginx...) and the
  relevant `docker compose logs` lines
- Serial monitor output or logs. **Remove WiFi credentials, tokens, IPs, host
  names, meeting titles and task texts** before pasting anything

## Project layout

See [Project layout](README.md#project-layout) in the README. In short:

- `esp32-rlcd-dashboard.ino` and `config.h`: entry point and settings
- `src/drivers/`: hardware, one driver per chip
- `src/net/`: WiFi, NTP, the HTTP endpoints the PC pushes the calendar to and
  the client that downloads the tasks
- `src/model/`: plain data and logic, **no hardware access**
- `src/ui/`: screen rendering, **no hardware access**
- `pc/`: the calendar bridge, a Python program that runs on a Windows PC
- `server/`: the tasks server, a Python program shipped as a Docker image
- `tools/screenshots/`: renders the README images on the PC

Keep the layering: `model/` and `ui/` must not touch hardware, because the
screenshot tool builds them on the host.

## Development setup

### Firmware

1. Copy `secrets.example.h` to `secrets.h` and fill it in. It is git-ignored,
   never commit it.
2. Install the **U8g2** library and the `esp32` core (tested with 3.3.12), and
   select the *16M Flash (3MB APP/9.9MB FATFS)* partition scheme.
3. Build and upload as described in
   [Getting started](README.md#getting-started).

There is no automated test suite for the firmware. Before opening a PR, make
sure it **compiles without new warnings**, with the features both on and off
(`CALENDAR_TOKEN`, `TASKS_URL`/`TASKS_TOKEN` set or not, `POWER_SAVING` true and
false), and, if you have the board, that you tried your change on it.

### Tasks server

It only uses the Python standard library (3.11+). Run it from `server/` without
Docker while you work on it:

```sh
cd server
TASKS_BOARD_TOKEN=dev-board TASKS_WEB_PASSWORD=dev-page-password TASKS_DATA_DIR=./data \
  python -m tasks_server --debug
```

Open `http://localhost:8765` (password `dev-page-password`) and fetch what the board gets:

```sh
curl -i -H "X-Token: dev-board" http://localhost:8765/api/board/tasks
```

Before opening a PR, also check that the image builds and starts healthy:

```sh
cp .env.example .env    # set the board token and the password
docker compose up -d --build tasks && docker compose ps
```

`server/data/` and `server/.env` are git-ignored.

### Calendar bridge

Create a virtual environment and install the requirements from `pc/`:

```sh
python -m venv .venv
.venv\Scripts\activate
pip install -r pc/requirements.txt
```

Copy `pc/config.example.ini` to your own config and never commit real tokens or
addresses.

### Screenshots

If you change how a screen looks, regenerate the images in `docs/images/` and
include them in your PR:

```sh
tools/screenshots/build.sh
```

It needs `gcc`, `g++` and `git` (Linux, macOS or WSL). Set `U8G2_DIR` to an
existing U8g2 library to skip the download.

## Code style

Match the surrounding code: naming, comment density and idioms.

- **C++**: follow the existing style in `src/`. Put pins, timings and thresholds
  in `config.h` instead of hard-coding them. Be careful with RAM and with
  anything that keeps WiFi or the CPU awake longer, since low power is a design
  goal.
- **Python**: keep to the standard library where possible (the tasks server
  has no dependencies at all), add type hints like the existing modules do, and
  keep the programs runnable with `python -m calendar_bridge` /
  `python -m tasks_server`. Server settings are environment variables: add new
  ones to `settings.py`, `.env.example`, `compose.yaml` and the table in
  `server/README.md`.
- **Docs**: if you add a setting, button action, endpoint or feature, update the
  README (and the relevant `pc/` or `server/` README) in the same PR.

## Commits and pull requests

1. Fork the repository and create a branch from `main`
   (for example `fix/battery-icon` or `feat/weather-screen`).
2. Keep each PR focused on one thing. Unrelated cleanups go in their own PR.
3. Write commit messages in the imperative, short summary first, matching the
   history, for example `Fix battery icon rendering` or
   `Add tasks screen with a web page`.
4. Open the PR against `main` and describe **what** changed and **why**. Link
   the issue it closes (`Closes #123`).
5. Mention how you tested it (board, calendar bridge, tasks server, screenshots) and attach
   updated screenshots for UI changes.

PRs are squash-merged, and the PR number is added to the title.

## Security

Do not open a public issue for something that exposes credentials, lets
someone on the network control the board, or gets past the tasks server's
tokens. Contact the maintainer privately
through GitHub instead. Never include tokens, WiFi passwords or `secrets.h` in
issues, PRs or screenshots.

## License

By contributing you agree that your contributions are licensed under the
[MIT License](LICENSE) that covers the project.
