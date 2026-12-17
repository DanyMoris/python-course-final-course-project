#!/usr/bin/env bash
set -euo pipefail

if (($# != 0)); then
    echo "Usage: $0" >&2
    exit 2
fi

PYTHON_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
SOLUTION_DIR="${SOLUTION_DIR:-$(cd -- "$PYTHON_DIR/.." && pwd -P)}"

BUILD_DIR="${BUILD_DIR:-$SOLUTION_DIR/cmake-build-debug}"
SERVER_BIN="${SERVER_BIN:-$BUILD_DIR/game_server}"
CONFIG_JSON="${CONFIG_JSON:-$SOLUTION_DIR/data/config.json}"
STATIC_DIR="${STATIC_DIR:-$SOLUTION_DIR/static}"
GAME_STATE_JSON="${GAME_STATE_JSON:-$PYTHON_DIR/game_state.json}"
PYTHON_BIN="$PYTHON_DIR/.venv/bin/python"
DASHBOARD_BIND_HOST="${DASHBOARD_BIND_HOST:-127.0.0.1}"
DASHBOARD_PORT="${DASHBOARD_PORT:-8000}"
WEBSOCKET_URL="${WEBSOCKET_URL:-ws://127.0.0.1:$DASHBOARD_PORT/ws/ingest}"

if [[ ! -x "$PYTHON_BIN" ]]; then
    echo "Python environment not found: $PYTHON_BIN" >&2
    echo "Create it with: python3 -m venv \"$PYTHON_DIR/.venv\"" >&2
    echo "Then install dependencies with: \"$PYTHON_BIN\" -m pip install -r \"$PYTHON_DIR/requirements.txt\"" >&2
    exit 1
fi

for required_path in "$CONFIG_JSON" "$STATIC_DIR" "$GAME_STATE_JSON"; do
    if [[ ! -e "$required_path" ]]; then
        echo "Required server data path does not exist: $required_path" >&2
        exit 1
    fi
done

if command -v cmake >/dev/null 2>&1; then
    cmake --build "$BUILD_DIR" --target game_server
elif [[ ! -x "$SERVER_BIN" ]]; then
    echo "CMake is unavailable and no built server exists at $SERVER_BIN" >&2
    exit 1
fi

if [[ ! -x "$SERVER_BIN" ]]; then
    echo "Built game server not found: $SERVER_BIN" >&2
    exit 1
fi

monitor_dir="$(mktemp -d "${TMPDIR:-/tmp}/server-monitor.XXXXXX")"
log_fifo="$monitor_dir/server-logs"
mkfifo -- "$log_fifo"

dashboard_pid=""
server_pid=""
collector_pid=""
cleanup() {
    exit_status=$?
    trap - EXIT INT TERM
    for pid in "$collector_pid" "$server_pid" "$dashboard_pid"; do
        if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
            kill "$pid" 2>/dev/null || true
        fi
    done
    for pid in "$collector_pid" "$server_pid" "$dashboard_pid"; do
        if [[ -n "$pid" ]]; then
            wait "$pid" 2>/dev/null || true
        fi
    done
    rm -f -- "$log_fifo"
    rmdir -- "$monitor_dir"
    exit "$exit_status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

(
    cd -- "$PYTHON_DIR"
    exec "$PYTHON_BIN" -m uvicorn server:app \
        --host "$DASHBOARD_BIND_HOST" --port "$DASHBOARD_PORT"
) &
dashboard_pid=$!

dashboard_ready=0
for _ in {1..50}; do
    if ! kill -0 "$dashboard_pid" 2>/dev/null; then
        echo "Dashboard server stopped before becoming ready." >&2
        exit 1
    fi
    if "$PYTHON_BIN" -c \
        'import sys, urllib.request; urllib.request.urlopen(sys.argv[1], timeout=1)' \
        "http://127.0.0.1:$DASHBOARD_PORT/api/health" 2>/dev/null; then
        dashboard_ready=1
        break
    fi
    sleep 0.2
done
if ((dashboard_ready == 0)); then
    echo "Dashboard did not become ready on port $DASHBOARD_PORT." >&2
    exit 1
fi

"$SERVER_BIN" \
    --config-file "$CONFIG_JSON" \
    --www-root "$STATIC_DIR" \
    --state-file "$GAME_STATE_JSON" \
    >"$log_fifo" &
server_pid=$!

echo "Dashboard: http://127.0.0.1:$DASHBOARD_PORT"
echo "Game server: http://127.0.0.1:8080"
echo "Game state: $GAME_STATE_JSON"

"$PYTHON_BIN" "$PYTHON_DIR/collector.py" \
    --server-pid "$server_pid" \
    --websocket-url "$WEBSOCKET_URL" \
    <"$log_fifo" &
collector_pid=$!

if wait "$collector_pid"; then
    collector_status=0
else
    collector_status=$?
fi
collector_pid=""

if kill -0 "$server_pid" 2>/dev/null; then
    kill "$server_pid" 2>/dev/null || true
fi
if wait "$server_pid"; then
    server_status=0
else
    server_status=$?
fi
server_pid=""

if ((collector_status != 0)); then
    exit "$collector_status"
fi
exit "$server_status"
