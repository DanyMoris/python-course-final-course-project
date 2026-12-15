# Server observability collector

The collector reads the C++ server's JSON Lines log stream from standard input,
samples WSL-wide and server-process resources, and forwards both message types to
the dashboard's WebSocket ingestion endpoint. The default endpoint is
`ws://127.0.0.1:8000/ws/ingest`; the FastAPI receiver will be added as the next
project component.

## Install

```bash
cd path/to/monitoring-project
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

## Run

Use the launcher to start the server, capture its PID, and send its stdout
through a FIFO to the collector. The server must write Boost.Log JSON Lines to
stdout. Replace the executable and arguments with your build's actual paths.

```bash
PYTHON_BIN=.venv/bin/python \
    ./run_monitored_server.sh /path/to/game_server /path/to/config.json /path/to/static
```

The server process is started before the collector, but opening the FIFO for
writing blocks until the collector is ready, so initial log lines are not lost.
The launcher terminates the server when the collector exits or receives
SIGINT/SIGTERM. Configure a different WebSocket address or sampling interval
with environment variables:

```bash
PYTHON_BIN=.venv/bin/python \
COLLECTOR_WEBSOCKET_URL=ws://127.0.0.1:8000/ws/ingest \
COLLECTOR_SAMPLE_INTERVAL=5 \
    ./run_monitored_server.sh /path/to/game_server /path/to/config.json /path/to/static
```

Run the collector tests with:

```bash
.venv/bin/python -m unittest discover -s tests -t . -v
```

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
