"""In-memory WebSocket receiver and Matplotlib dashboard for server metrics."""

import asyncio
from collections import deque
from datetime import datetime
import json
import math
from pathlib import Path
import threading
from typing import Any

from fastapi import FastAPI, HTTPException, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, Response
from matplotlib.backends.backend_agg import FigureCanvasAgg
from matplotlib.figure import Figure


BASE_DIR = Path(__file__).resolve().parent
INDEX_FILE = BASE_DIR / "static" / "index.html"
MAX_HISTORY = 240
MAX_RECENT_LOGS = 30
MAX_MESSAGE_BYTES = 1_048_576
SUPPORTED_TYPES = {"server_log", "resource_sample", "golden_signals"}


class DashboardStore:
    """Keep a bounded, process-local view of the latest telemetry."""

    def __init__(self) -> None:
        self.history: deque[dict[str, Any]] = deque(maxlen=MAX_HISTORY)
        self.recent_logs: deque[dict[str, Any]] = deque(maxlen=MAX_RECENT_LOGS)
        self.latest: dict[str, dict[str, Any]] = {}
        self.active_connections = 0
        self.received_messages = 0
        self.invalid_messages = 0
        self.last_received_at: str | None = None

    def validate(self, message: Any) -> dict[str, Any]:
        if not isinstance(message, dict):
            raise ValueError("message must be a JSON object")
        schema_version = message.get("schema_version")
        if type(schema_version) is not int or schema_version != 1:
            raise ValueError("unsupported schema_version")

        message_type = message.get("type")
        if message_type not in SUPPORTED_TYPES:
            raise ValueError("unsupported message type")
        if not isinstance(message.get("observed_at"), str):
            raise ValueError("observed_at must be a string")

        if message_type == "golden_signals":
            for section in ("latency", "traffic", "errors", "saturation"):
                if not isinstance(message.get(section), dict):
                    raise ValueError(f"{section} must be an object")
        elif message_type == "resource_sample":
            if not isinstance(message.get("host"), dict):
                raise ValueError("host must be an object")
            if not isinstance(message.get("errors"), dict):
                raise ValueError("errors must be an object")
        elif message_type == "server_log":
            if "record" not in message and "raw" not in message:
                raise ValueError("server_log must contain record or raw")

        return message

    def add(self, message: dict[str, Any]) -> None:
        message_type = message["type"]
        self.latest[message_type] = message
        self.received_messages += 1
        self.last_received_at = datetime.now().astimezone().isoformat(
            timespec="seconds"
        )

        if message_type == "golden_signals":
            self.history.append(message)
        elif message_type == "server_log":
            self.recent_logs.appendleft(message)

    def dashboard(self) -> dict[str, Any]:
        return {
            "status": "connected" if self.active_connections else "disconnected",
            "active_connections": self.active_connections,
            "received_messages": self.received_messages,
            "invalid_messages": self.invalid_messages,
            "last_received_at": self.last_received_at,
            "latest": {
                "golden_signals": self.latest.get("golden_signals"),
                "resource_sample": self.latest.get("resource_sample"),
            },
            "history": list(self.history),
            "recent_logs": list(self.recent_logs),
        }


store = DashboardStore()
app = FastAPI(
    title="Server Observatory",
    description="Live, in-memory telemetry dashboard for the game server.",
    version="0.1.0",
)


@app.get("/", include_in_schema=False)
async def dashboard_page() -> FileResponse:
    return FileResponse(INDEX_FILE)


@app.get("/api/health")
async def health() -> dict[str, str]:
    return {"status": "ok"}


@app.get("/api/dashboard")
async def dashboard_data() -> dict[str, Any]:
    return store.dashboard()


@app.get("/api/charts/{signal}.png")
async def chart_image(signal: str) -> Response:
    chart_data = list(store.history)
    if signal not in {"latency", "traffic", "errors", "saturation"}:
        raise HTTPException(status_code=404, detail="Unknown signal chart")

    image = await asyncio.to_thread(render_chart, signal, chart_data)
    return Response(
        content=image,
        media_type="image/png",
        headers={"Cache-Control": "no-store"},
    )


@app.websocket("/ws/ingest")
async def ingest(websocket: WebSocket) -> None:
    await websocket.accept()
    store.active_connections += 1
    try:
        while True:
            raw_message = await websocket.receive_text()
            if len(raw_message.encode("utf-8")) > MAX_MESSAGE_BYTES:
                store.invalid_messages += 1
                continue
            try:
                payload = json.loads(raw_message, parse_constant=_reject_json_constant)
                message = store.validate(payload)
            except (json.JSONDecodeError, ValueError, TypeError):
                store.invalid_messages += 1
                continue
            store.add(message)
    except WebSocketDisconnect:
        pass
    finally:
        store.active_connections = max(0, store.active_connections - 1)


CHART_CONFIG: dict[str, dict[str, Any]] = {
    "latency": {
        "title": "Latency",
        "ylabel": "Response time · ms",
        "lines": (
            ("p50_ms", "p50", "#56d6c9"),
            ("p95_ms", "p95", "#8d7cff"),
            ("p99_ms", "p99", "#ff8f70"),
        ),
    },
    "traffic": {
        "title": "Traffic",
        "ylabel": "Requests per second",
        "lines": (
            ("requests_per_second", "Requests", "#56d6c9"),
            ("responses_per_second", "Responses", "#8d7cff"),
        ),
    },
    "errors": {
        "title": "Errors",
        "ylabel": "Count / percent",
        "lines": (
            ("http_error_rate_percent", "HTTP 5xx rate · %", "#ff6d86"),
            ("boost_error_log_events", "Boost error logs", "#ffb454"),
        ),
    },
    "saturation": {
        "title": "Saturation",
        "ylabel": "Resource utilization · %",
        "lines": (
            ("host_cpu_percent", "WSL CPU", "#56d6c9"),
            ("server_cpu_percent", "Server CPU", "#8d7cff"),
            ("host_memory_used_percent", "WSL memory", "#ffb454"),
            ("server_memory_percent", "Server memory", "#ff6d86"),
        ),
    },
}
_PLOT_LOCK = threading.Lock()


def _finite_number(value: Any) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    return number if math.isfinite(number) else None


def _reject_json_constant(value: str) -> None:
    raise ValueError(f"{value} is not valid JSON")


def _metric_value(message: dict[str, Any], signal: str, name: str) -> float | None:
    section = {
        "latency": "latency",
        "traffic": "traffic",
        "errors": "errors",
        "saturation": "saturation",
    }[signal]
    metrics = message.get(section)
    if not isinstance(metrics, dict):
        return None
    return _finite_number(metrics.get(name))


def render_chart(signal: str, history: list[dict[str, Any]]) -> bytes:
    """Render one signal using an isolated Matplotlib figure."""
    with _PLOT_LOCK:
        return _render_chart(signal, history)


def _render_chart(signal: str, history: list[dict[str, Any]]) -> bytes:
    config = CHART_CONFIG[signal]
    figure = Figure(figsize=(8, 2.45), dpi=140, facecolor="#111b2b")
    canvas = FigureCanvasAgg(figure)
    axis = figure.add_subplot(1, 1, 1)
    axis.set_facecolor("#111b2b")
    axis.tick_params(colors="#8693a8", labelsize=8)
    axis.spines[["top", "right"]].set_visible(False)
    axis.spines[["left", "bottom"]].set_color("#2b374b")
    axis.grid(axis="y", color="#29354a", linewidth=0.7, alpha=0.75)
    axis.set_ylabel(config["ylabel"], color="#9ba8bd", fontsize=8)
    axis.set_xlabel("Recent sampling windows", color="#728097", fontsize=8)

    points = history[-MAX_HISTORY:]
    x_values = list(range(len(points)))
    for metric_name, label, color in config["lines"]:
        values = [_metric_value(point, signal, metric_name) for point in points]
        if any(value is not None for value in values):
            axis.plot(
                x_values,
                values,
                label=label,
                color=color,
                linewidth=1.8,
                marker="o",
                markersize=2.5,
            )

    if not points or not any(
        any(_metric_value(point, signal, name) is not None for point in points)
        for name, _, _ in config["lines"]
    ):
        axis.text(
            0.5,
            0.5,
            "Waiting for telemetry…",
            color="#8693a8",
            ha="center",
            va="center",
            transform=axis.transAxes,
            fontsize=10,
        )
    else:
        legend = axis.legend(
            loc="upper left",
            frameon=False,
            ncol=min(4, len(config["lines"])),
            fontsize=8,
        )
        for text in legend.get_texts():
            text.set_color("#9ba8bd")

    figure.tight_layout(pad=1.4)
    from io import BytesIO

    image = BytesIO()
    canvas.print_png(image)
    return image.getvalue()
