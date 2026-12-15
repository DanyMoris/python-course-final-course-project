#!/usr/bin/env python3
"""Forward server logs and WSL resource snapshots to the dashboard WebSocket."""

import argparse
import asyncio
import math
import json
import os
import subprocess
import sys
import time
from datetime import datetime, timezone
from typing import Any


DEFAULT_WEBSOCKET_URL = "ws://127.0.0.1:8000/ws/ingest"
COMMAND_TIMEOUT_SECONDS = 5
MAX_QUEUED_MESSAGES = 1_000


class GoldenSignalsWindow:
    def __init__(self) -> None:
        self.started_at = time.monotonic()
        self.requests_received = 0
        self.responses_sent = 0
        self.http_5xx = 0
        self.error_log_events = 0
        self.malformed_log_lines = 0
        self.latencies_ms: list[float] = []

    def record(self, message: dict[str, Any]) -> None:
        if message.get("type") != "server_log":
            return

        if message.get("parse_error") is not None:
            self.malformed_log_lines += 1
            return

        record = message.get("record")
        if not isinstance(record, dict):
            return

        event = record.get("message")
        data = record.get("data")
        if not isinstance(data, dict):
            data = {}

        if event == "request received":
            self.requests_received += 1
        elif event == "response sent":
            self.responses_sent += 1
            status_code = data.get("code")
            if isinstance(status_code, int) and status_code >= 500:
                self.http_5xx += 1

            response_time = data.get("response_time")
            if isinstance(response_time, (int, float)) and response_time >= 0:
                self.latencies_ms.append(float(response_time))
        elif record.get("severity") in {"error", "fatal"} or event == "error":
            self.error_log_events += 1

    def snapshot(
        self,
        resource_sample: dict[str, Any],
        queue_depth: int,
        queue_capacity: int,
    ) -> dict[str, Any]:
        elapsed = max(time.monotonic() - self.started_at, 0.001)
        host = resource_sample["host"]
        process = resource_sample.get("server_process") or {}
        memory = host.get("memory_bytes") or {}
        memory_total = memory.get("total")
        memory_used = memory.get("used")
        memory_used_percent = (
            round(100 * memory_used / memory_total, 2)
            if isinstance(memory_total, (int, float))
            and memory_total > 0
            and isinstance(memory_used, (int, float))
            else None
        )

        response_count = self.responses_sent
        error_rate = (
            round(100 * self.http_5xx / response_count, 2)
            if response_count
            else None
        )
        latencies = sorted(self.latencies_ms)
        latency_metrics = {
            "sample_count": len(latencies),
            "mean_ms": round(sum(latencies) / len(latencies), 2)
            if latencies
            else None,
            "p50_ms": self._percentile(latencies, 0.50),
            "p95_ms": self._percentile(latencies, 0.95),
            "p99_ms": self._percentile(latencies, 0.99),
            "max_ms": max(latencies) if latencies else None,
        }
        queue_utilization = (
            round(100 * queue_depth / queue_capacity, 2) if queue_capacity else 0
        )

        metrics = {
            "schema_version": 1,
            "type": "golden_signals",
            "observed_at": utc_now(),
            "window_seconds": round(elapsed, 3),
            "latency": latency_metrics,
            "traffic": {
                "requests_received": self.requests_received,
                "responses_sent": response_count,
                "requests_per_second": round(self.requests_received / elapsed, 2),
                "responses_per_second": round(response_count / elapsed, 2),
            },
            "errors": {
                "http_5xx": self.http_5xx,
                "http_error_rate_percent": error_rate,
                "boost_error_log_events": self.error_log_events,
                "malformed_log_lines": self.malformed_log_lines,
            },
            "saturation": {
                "host_cpu_percent": host.get("cpu_percent"),
                "host_memory_used_percent": memory_used_percent,
                "server_cpu_percent": process.get("cpu_percent_interval"),
                "server_memory_percent": process.get("memory_percent"),
                "collector_queue_depth": queue_depth,
                "collector_queue_capacity": queue_capacity,
                "collector_queue_utilization_percent": queue_utilization,
            },
        }

        self.started_at = time.monotonic()
        self.requests_received = 0
        self.responses_sent = 0
        self.http_5xx = 0
        self.error_log_events = 0
        self.malformed_log_lines = 0
        self.latencies_ms = []
        return metrics

    @staticmethod
    def _percentile(values: list[float], percentile: float) -> float | None:
        if not values:
            return None
        position = (len(values) - 1) * percentile
        lower = math.floor(position)
        upper = math.ceil(position)
        result = values[lower] + (values[upper] - values[lower]) * (
            position - lower
        )
        return round(result, 2)


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace(
        "+00:00", "Z"
    )


def run_command(command: list[str]) -> tuple[str | None, str | None]:
    try:
        result = subprocess.run(
            command,
            check=False,
            capture_output=True,
            text=True,
            timeout=COMMAND_TIMEOUT_SECONDS,
            env={**os.environ, "LC_ALL": "C"},
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        return None, str(error)

    if result.returncode != 0:
        detail = result.stderr.strip() or f"command exited with {result.returncode}"
        return None, detail
    return result.stdout.strip(), None


def parse_free_output(output: str) -> dict[str, int]:
    lines = [line.split() for line in output.splitlines()]
    header = next((line for line in lines if line and line[0] == "Mem:"), None)
    if header is None:
        raise ValueError("free output did not contain a Mem row")

    labels = ("total", "used", "free", "shared", "buff_cache", "available")
    values = header[1:]
    if len(values) < 4:
        raise ValueError("free Mem row contained too few values")

    memory = {
        label: int(value)
        for label, value in zip(labels, values, strict=False)
    }

    swap_row = next((line for line in lines if line and line[0] == "Swap:"), None)
    if swap_row is not None and len(swap_row) >= 4:
        memory["swap_total"] = int(swap_row[1])
        memory["swap_used"] = int(swap_row[2])
        memory["swap_free"] = int(swap_row[3])
    return memory


def parse_cpu_counters(output: str) -> tuple[int, int]:
    cpu_line = next(
        (line.split() for line in output.splitlines() if line.startswith("cpu ")),
        None,
    )
    if cpu_line is None or len(cpu_line) < 5:
        raise ValueError("/proc/stat did not contain aggregate CPU counters")

    counters = [int(value) for value in cpu_line[1:]]
    total = sum(counters[:8])
    idle = counters[3] + counters[4]
    return total, idle


def parse_process_cpu_ticks(output: str) -> int:
    command_end = output.rfind(")")
    if command_end < 0:
        raise ValueError("/proc/PID/stat did not contain a process name")

    fields = output[command_end + 1 :].split()
    if len(fields) <= 12:
        raise ValueError("/proc/PID/stat did not contain CPU time counters")
    return int(fields[11]) + int(fields[12])


def calculate_cpu_percent(
    previous: tuple[int, int] | None, current: tuple[int, int]
) -> float | None:
    if previous is None:
        return None

    total_delta = current[0] - previous[0]
    idle_delta = current[1] - previous[1]
    if total_delta <= 0:
        return None
    return round(100 * (total_delta - idle_delta) / total_delta, 2)


def calculate_process_cpu_percent(
    previous: tuple[int, float] | None,
    current: tuple[int, float],
    clock_ticks_per_second: int,
) -> float | None:
    if previous is None:
        return None

    elapsed_seconds = current[1] - previous[1]
    tick_delta = current[0] - previous[0]
    if elapsed_seconds <= 0 or tick_delta < 0:
        return None
    return round(100 * tick_delta / clock_ticks_per_second / elapsed_seconds, 2)


def parse_process_output(output: str) -> dict[str, Any]:
    fields = output.split(None, 6)
    if len(fields) != 7:
        raise ValueError("ps output did not contain all expected process fields")

    pid, cpu, memory, rss_kb, virtual_kb, elapsed, name = fields
    return {
        "pid": int(pid),
        "cpu_percent_since_start": float(cpu),
        "memory_percent": float(memory),
        "rss_bytes": int(rss_kb) * 1024,
        "virtual_memory_bytes": int(virtual_kb) * 1024,
        "elapsed": elapsed,
        "name": name,
    }


def collect_resources(
    server_pid: int,
    previous_cpu_counters: tuple[int, int] | None,
    previous_process_cpu: tuple[int, float] | None,
) -> tuple[
    dict[str, Any],
    tuple[int, int] | None,
    tuple[int, float] | None,
]:
    errors: dict[str, str] = {}

    def command_output(name: str, command: list[str]) -> str | None:
        output, error = run_command(command)
        if error is not None:
            errors[name] = error
        return output

    cpu_count_output = command_output("cpu_count", ["nproc"])
    memory_output = command_output("memory", ["free", "-b"])
    load_output = command_output("load_average", ["cat", "/proc/loadavg"])
    cpu_output = command_output("system_cpu", ["cat", "/proc/stat"])
    kernel_output = command_output(
        "kernel_release", ["cat", "/proc/sys/kernel/osrelease"]
    )
    process_output = command_output(
        "server_process",
        [
            "ps",
            "-p",
            str(server_pid),
            "-o",
            "pid=,pcpu=,pmem=,rss=,vsz=,etime=,comm=",
        ],
    )
    process_stat_output = command_output(
        "server_process_cpu", ["cat", f"/proc/{server_pid}/stat"]
    )
    process_sampled_at = time.monotonic()

    cpu_counters = None
    system_cpu_percent = None
    if cpu_output is not None:
        try:
            cpu_counters = parse_cpu_counters(cpu_output)
            system_cpu_percent = calculate_cpu_percent(
                previous_cpu_counters, cpu_counters
            )
        except ValueError as error:
            errors["system_cpu"] = str(error)

    memory = None
    if memory_output is not None:
        try:
            memory = parse_free_output(memory_output)
        except ValueError as error:
            errors["memory"] = str(error)

    load_average = None
    if load_output is not None:
        try:
            values = load_output.split()
            load_average = {
                "one_minute": float(values[0]),
                "five_minutes": float(values[1]),
                "fifteen_minutes": float(values[2]),
            }
        except (IndexError, ValueError) as error:
            errors["load_average"] = f"could not parse /proc/loadavg: {error}"

    process = None
    if process_output is not None:
        try:
            process = parse_process_output(process_output)
        except (ValueError, IndexError) as error:
            errors["server_process"] = str(error)

    process_cpu_sample = None
    if process_stat_output is not None:
        try:
            process_ticks = parse_process_cpu_ticks(process_stat_output)
            process_cpu_sample = (process_ticks, process_sampled_at)
            if process is not None:
                process["cpu_percent_interval"] = calculate_process_cpu_percent(
                    previous_process_cpu,
                    process_cpu_sample,
                    os.sysconf("SC_CLK_TCK"),
                )
        except (ValueError, OSError) as error:
            errors["server_process_cpu"] = str(error)

    cpu_count = None
    if cpu_count_output is not None:
        try:
            cpu_count = int(cpu_count_output)
        except ValueError as error:
            errors["cpu_count"] = f"could not parse nproc output: {error}"

    kernel_release = kernel_output or ""
    snapshot = {
        "schema_version": 1,
        "type": "resource_sample",
        "observed_at": utc_now(),
        "host": {
            "wsl_detected": "microsoft" in kernel_release.lower()
            or "wsl" in kernel_release.lower(),
            "kernel_release": kernel_release or None,
            "logical_cpu_count": cpu_count,
            "cpu_percent": system_cpu_percent,
            "load_average": load_average,
            "memory_bytes": memory,
        },
        "server_process": process,
        "errors": errors,
    }
    return (
        snapshot,
        cpu_counters or previous_cpu_counters,
        process_cpu_sample or previous_process_cpu,
    )


def make_log_message(line: str) -> dict[str, Any]:
    raw = line.rstrip("\r\n")
    try:
        record = json.loads(raw)
    except json.JSONDecodeError as error:
        return {
            "schema_version": 1,
            "type": "server_log",
            "observed_at": utc_now(),
            "record": None,
            "raw": raw,
            "parse_error": str(error),
        }

    if not isinstance(record, dict):
        return {
            "schema_version": 1,
            "type": "server_log",
            "observed_at": utc_now(),
            "record": None,
            "raw": raw,
            "parse_error": "log record must be a JSON object",
        }

    return {
        "schema_version": 1,
        "type": "server_log",
        "observed_at": utc_now(),
        "record": record,
    }


async def read_stdin(
    queue: asyncio.Queue[dict[str, Any] | None],
    metrics_window: GoldenSignalsWindow,
) -> None:
    while True:
        line = await asyncio.to_thread(sys.stdin.readline)
        if not line:
            return
        message = make_log_message(line)
        metrics_window.record(message)
        await queue.put(message)


async def sample_resources(
    queue: asyncio.Queue[dict[str, Any] | None],
    stop_event: asyncio.Event,
    server_pid: int,
    interval: float,
    metrics_window: GoldenSignalsWindow,
) -> None:
    previous_cpu_counters = None
    previous_process_cpu = None

    async def emit_sample() -> None:
        nonlocal previous_cpu_counters, previous_process_cpu
        (
            snapshot,
            previous_cpu_counters,
            previous_process_cpu,
        ) = await asyncio.to_thread(
            collect_resources,
            server_pid,
            previous_cpu_counters,
            previous_process_cpu,
        )
        await queue.put(snapshot)
        await queue.put(
            metrics_window.snapshot(snapshot, queue.qsize(), queue.maxsize)
        )

    while not stop_event.is_set():
        await emit_sample()
        try:
            await asyncio.wait_for(stop_event.wait(), timeout=interval)
        except TimeoutError:
            pass
    await emit_sample()


async def forward_messages(
    queue: asyncio.Queue[dict[str, Any] | None], websocket_url: str
) -> None:
    import websockets
    from websockets.exceptions import WebSocketException

    retry_delay = 1.0
    pending_message: dict[str, Any] | None = None
    while True:
        try:
            async with websockets.connect(websocket_url, open_timeout=10) as socket:
                retry_delay = 1.0
                while True:
                    if pending_message is None:
                        pending_message = await queue.get()
                    if pending_message is None:
                        return

                    await socket.send(
                        json.dumps(
                            pending_message,
                            separators=(",", ":"),
                            ensure_ascii=False,
                        )
                    )
                    pending_message = None
                    queue.task_done()
        except (OSError, WebSocketException) as error:
            print(
                f"WebSocket connection failed ({error}); retrying in "
                f"{retry_delay:g}s",
                file=sys.stderr,
            )
            await asyncio.sleep(retry_delay)
            retry_delay = min(retry_delay * 2, 30.0)


async def run_collector(args: argparse.Namespace) -> None:
    queue: asyncio.Queue[dict[str, Any] | None] = asyncio.Queue(
        maxsize=MAX_QUEUED_MESSAGES
    )
    stop_event = asyncio.Event()
    metrics_window = GoldenSignalsWindow()
    stdin_task = asyncio.create_task(read_stdin(queue, metrics_window))
    sampler_task = asyncio.create_task(
        sample_resources(
            queue,
            stop_event,
            args.server_pid,
            args.sample_interval,
            metrics_window,
        )
    )
    sender_task = asyncio.create_task(forward_messages(queue, args.websocket_url))

    try:
        await stdin_task
    except BaseException:
        stop_event.set()
        sampler_task.cancel()
        sender_task.cancel()
        await asyncio.gather(sampler_task, sender_task, return_exceptions=True)
        raise

    stop_event.set()
    await sampler_task
    await queue.put(None)
    await sender_task


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Forward JSON Lines server logs and resource samples over WebSocket."
    )
    parser.add_argument(
        "--server-pid",
        required=True,
        type=int,
        help="PID of the server process to include in resource samples",
    )
    parser.add_argument(
        "--websocket-url",
        default=DEFAULT_WEBSOCKET_URL,
        help=f"ingestion WebSocket URL (default: {DEFAULT_WEBSOCKET_URL})",
    )
    parser.add_argument(
        "--sample-interval",
        default=5.0,
        type=float,
        help="resource sampling interval in seconds (default: 5)",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    if args.server_pid <= 0:
        raise SystemExit("--server-pid must be a positive integer")
    if args.sample_interval <= 0:
        raise SystemExit("--sample-interval must be greater than zero")

    try:
        asyncio.run(run_collector(args))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
