# Task list server for the ESP32 RLCD dashboard.
# Only the Python standard library is used: no dependencies to install.
#
#   docker compose up -d --build        (see compose.yaml and README.md)
FROM python:3.12-slim

LABEL org.opencontainers.image.title="rlcd-tasks-server" \
      org.opencontainers.image.description="Task list web page; the ESP32 RLCD dashboard downloads the tasks from it" \
      org.opencontainers.image.source="https://github.com/paurussy/esp32-rlcd-dashboard" \
      org.opencontainers.image.licenses="MIT"

ENV PYTHONUNBUFFERED=1 \
    PYTHONDONTWRITEBYTECODE=1 \
    TASKS_DATA_DIR=/data \
    TASKS_PORT=8765

# Unprivileged user; /data is the volume with tasks.json
RUN groupadd --system --gid 10001 tasks \
 && useradd --system --uid 10001 --gid tasks --no-create-home --shell /usr/sbin/nologin tasks \
 && mkdir /data && chown tasks:tasks /data

WORKDIR /app
COPY tasks_server/ ./tasks_server/

USER tasks
VOLUME /data
EXPOSE 8765

HEALTHCHECK --interval=30s --timeout=5s --start-period=10s --retries=3 \
  CMD ["python", "-c", "import os, urllib.request; urllib.request.urlopen(f\"http://127.0.0.1:{os.environ.get('TASKS_PORT', '8765')}/healthz\", timeout=4)"]

CMD ["python", "-m", "tasks_server"]
