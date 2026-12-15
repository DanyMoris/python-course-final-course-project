# Server observability collector

The Python utility collects Boost.Log JSON Lines and WSL/server resource samples,
then displays the four golden signals in a live FastAPI dashboard. The receiver
keeps telemetry in bounded in-memory buffers only; restarting it clears the data.

## Install

```bash
cd path/to/monitoring-project
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

## Start the dashboard

Start the receiver from the project directory:

```bash
.venv/bin/uvicorn server:app --host 127.0.0.1 --port 8000
```

Open `http://localhost:8000` in a browser. The four named widgets show **Latency,
Traffic, Errors, and Saturation**, each with current window values and its own
Matplotlib chart. The page polls the in-memory dashboard API every 1.5 seconds.
The ingestion WebSocket is `ws://127.0.0.1:8000/ws/ingest`.
Run a single Uvicorn worker: each worker has independent in-memory telemetry.

The receiver has no authentication and is intended for local development.
Keep it bound to loopback; do not expose it directly to an untrusted network.

## Run the monitored game server

In another terminal, launch the server through the FIFO-based wrapper. The
server must write Boost.Log JSON Lines to stdout. Provide the server executable
and its normal arguments:

```bash
PYTHON_BIN=.venv/bin/python \
    ./run_monitored_server.sh /path/to/game_server /path/to/config.json /path/to/static
```

The launcher starts the server first, obtains its PID, and connects its stdout to
the collector through a FIFO. Opening the FIFO blocks until the collector is
ready, so startup logs are preserved. `Ctrl+C` stops both collector and server.
Override the WebSocket endpoint or resource sampling interval if needed:

```bash
PYTHON_BIN=.venv/bin/python \
COLLECTOR_WEBSOCKET_URL=ws://127.0.0.1:8000/ws/ingest \
COLLECTOR_SAMPLE_INTERVAL=5 \
    ./run_monitored_server.sh /path/to/game_server /path/to/config.json /path/to/static
```

The dashboard also exposes `GET /api/health`, `GET /api/dashboard`, and
`GET /api/charts/{latency|traffic|errors|saturation}.png`. Swagger documentation
is available at `/docs`.

## Metrics

The collector sends one JSON object per WebSocket message. Every message has
`schema_version`, `type`, and `observed_at` fields. `server_log` messages contain
the parsed Boost.Log record in `record`; malformed or non-object lines are
forwarded with `record: null`, the original line in `raw`, and a `parse_error`.
`resource_sample` messages contain WSL host metrics under `host`, process
metrics under `server_process`, and command or parsing failures under `errors`.

System CPU percentage is calculated from `/proc/stat` counter deltas, so the
first resource sample reports it as `null`. Process samples include
`cpu_percent_interval`, calculated from `/proc/PID/stat` between samples, and
`cpu_percent_since_start` from `ps` for comparison. The first interval value is
`null`. CPU and memory values are sampled from inside WSL and may reflect WSL's
virtual machine limits rather than the physical host's total resources.

The collector uses a bounded in-memory queue and retries WebSocket connection
failures with exponential backoff. If the receiver is unavailable for a long
time, backpressure eventually reaches the log input rather than allowing memory
to grow without limit.

Each `golden_signals` message summarizes the preceding sampling window:

- **Latency:** mean and p50/p95/p99/max response times in milliseconds, based on
  `response sent` records.
- **Traffic:** request and response counts and per-second rates.
- **Errors:** HTTP 5xx count and rate, Boost `error` log count, and malformed
  input-line count. The HTTP error rate uses completed responses as its
  denominator; error log records are reported separately to avoid pretending
  they map one-to-one to failed requests.
- **Saturation:** WSL CPU and memory use, server-process CPU and memory, and
  collector queue utilization.

Rates and percentiles are `null` when their denominator or sample set is empty.
The current C++ JSON formatter does not include Boost severity as a JSON field;
the collector therefore counts records whose message is `error`, as currently
emitted by `LogNetworkError`.

## Tests

```bash
.venv/bin/python -m unittest discover -s tests -t . -v
```
