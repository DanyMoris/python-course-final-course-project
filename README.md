# Server observability collector

This Python utility collects Boost.Log JSON Lines and WSL/server resource
samples, computes latency, traffic, errors, and saturation metrics, and displays
them in a FastAPI dashboard with Matplotlib charts. PostgreSQL stores periodic
snapshots and individual server log records.

## Install

```bash
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

## Configure PostgreSQL

The database must already exist. Copy the example URL file and add the
credentials for your local PostgreSQL instance:

```bash
cp database_url.txt.example database_url.txt
```

Edit `database_url.txt` to contain a single SQLAlchemy PostgreSQL URL, for
example:

```text
postgresql+psycopg://postgres:URL_ENCODED_PASSWORD@127.0.0.1:5433/server_observatory
```

URL-encode special characters in the password. `database_url.txt` is ignored
by Git and should never be committed. If the file is absent, the app falls back
to `DATABASE_URL` or the supported `DB_*`, `PG*`, and `POSTGRES_*` environment
variables.

The receiver creates missing tables and indexes in the selected database's
`public` schema during startup. The database itself must exist. `GET
/api/health` reports the connection target and row counts; the startup log
reports the target and created table names without printing the password.

`server_logs` stores every incoming `server_log` message, including indexed
timestamp, severity, event, URI, status, and response-time fields, as well as
the complete parsed JSON record (or raw malformed line). `server_snapshots`
stores all four signal sections and the latest resource sample no more
frequently than every 60 seconds by default. Retention runs at startup and
every six hours, removing snapshots older than 30 days and logs older than
7 days. The retention periods can be set with `SNAPSHOT_RETENTION_DAYS` and
`LOG_RETENTION_DAYS`; the snapshot interval can be set with
`SNAPSHOT_INTERVAL_SECONDS`.

## Start the dashboard and collector

Start the FastAPI receiver in one terminal:

```bash
.venv/bin/uvicorn server:app --host 127.0.0.1 --port 8000
```

Then launch the game server through the FIFO wrapper in another terminal. It
starts the server, obtains its PID, and forwards stdout to the collector:

```bash
PYTHON_BIN=.venv/bin/python \
    ./run_monitored_server.sh /path/to/game_server [server arguments...]
```

The server should emit Boost.Log JSON Lines to stdout. The collector connects to
`ws://127.0.0.1:8000/ws/ingest` by default. Set
`COLLECTOR_WEBSOCKET_URL` or `COLLECTOR_SAMPLE_INTERVAL` to override its URL or
resource-sampling interval. Press `Ctrl+C` to stop the server and collector;
stop Uvicorn separately.

Open `http://127.0.0.1:8000` for the four named widgets: **Latency, Traffic,
Errors, and Saturation**. Each includes current values and a Matplotlib chart.
The dashboard also exposes `GET /api/dashboard`, `GET /api/health`, and
`GET /api/charts/{latency|traffic|errors|saturation}.png`; Swagger is at
`/docs`. Use one Uvicorn worker. This development service has no authentication
and should remain bound to loopback.

## Telemetry

Each WebSocket message is a JSON object with `schema_version`, `type`, and
`observed_at`. Message types are `server_log`, `resource_sample`, and
`golden_signals`. Log records provide request/response counts, HTTP 5xx rates,
Boost error counts, and response latency percentiles. Resource samples include
WSL host CPU/memory and server-process CPU/memory.

The collector uses a bounded queue and retries WebSocket connection failures
with exponential backoff. Resource and golden-signal values remain live in
memory between snapshot writes; database history persists across restarts.

## Tests

```bash
.venv/bin/python -m unittest discover -s tests -t . -v
```

Database persistence and retention tests use in-memory SQLite and do not
require PostgreSQL. Integration with PostgreSQL can be checked at
`http://127.0.0.1:8000/api/health`.
