#!/usr/bin/env bash
set -euo pipefail

if (($# == 0)); then
    echo "Usage: $0 SERVER_EXECUTABLE [SERVER_ARGUMENT ...]" >&2
    exit 2
fi

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
python_bin="${PYTHON_BIN:-python3}"
server_executable="$1"
shift
collector_args=()

if [[ -n "${COLLECTOR_WEBSOCKET_URL:-}" ]]; then
    collector_args+=(--websocket-url "$COLLECTOR_WEBSOCKET_URL")
fi
if [[ -n "${COLLECTOR_SAMPLE_INTERVAL:-}" ]]; then
    collector_args+=(--sample-interval "$COLLECTOR_SAMPLE_INTERVAL")
fi

monitor_dir="$(mktemp -d "${TMPDIR:-/tmp}/server-monitor.XXXXXX")"
log_fifo="${monitor_dir}/server-logs"

server_pid=""
cleanup() {
    exit_status=$?
    trap - EXIT INT TERM
    if [[ -n "$server_pid" ]] && kill -0 "$server_pid" 2>/dev/null; then
        kill "$server_pid" 2>/dev/null || true
    fi
    if [[ -n "$server_pid" ]]; then
        wait "$server_pid" 2>/dev/null || true
    fi
    rm -f -- "$log_fifo"
    rmdir -- "$monitor_dir"
    exit "$exit_status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkfifo -- "$log_fifo"
"$server_executable" "$@" >"$log_fifo" &
server_pid=$!

"$python_bin" "$script_dir/collector.py" \
    --server-pid "$server_pid" \
    "${collector_args[@]}" \
    <"$log_fifo"
