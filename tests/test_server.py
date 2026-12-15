import asyncio
from datetime import datetime, timezone
import json
import os
import tempfile
import unittest
from unittest.mock import patch

from fastapi import WebSocketDisconnect

import server
from server import MAX_HISTORY, DashboardStore, render_chart


def golden_signal(timestamp, **sections):
    defaults = {
        "latency": {},
        "traffic": {},
        "errors": {},
        "saturation": {},
    }
    defaults.update(sections)
    return {
        "schema_version": 1,
        "type": "golden_signals",
        "observed_at": timestamp,
        "window_seconds": 5,
        **defaults,
    }


class DashboardStoreTests(unittest.TestCase):
    def test_accepts_and_tracks_golden_signal_metrics(self):
        store = DashboardStore()
        message = golden_signal(
            "2026-12-15T10:00:00Z",
            latency={"p95_ms": 31.5},
            traffic={"requests_per_second": 8.0},
            errors={"http_5xx": 1},
            saturation={"host_cpu_percent": 42.0},
        )

        accepted = store.validate(message)
        store.add(accepted)
        dashboard = store.dashboard()

        self.assertEqual(dashboard["latest"]["golden_signals"], message)
        self.assertEqual(dashboard["history"], [message])
        self.assertEqual(dashboard["received_messages"], 1)
        self.assertIsNotNone(dashboard["last_received_at"])

    def test_rejects_bad_schema_version_and_unknown_message_type(self):
        store = DashboardStore()
        with self.assertRaises(ValueError):
            store.validate(golden_signal("now", schema_version=True))
        with self.assertRaises(ValueError):
            store.validate(
                {
                    "schema_version": 1,
                    "type": "unexpected",
                    "observed_at": "now",
                }
            )

    def test_keeps_only_configured_history_size(self):
        store = DashboardStore()
        for index in range(MAX_HISTORY + 1):
            message = golden_signal(
                "2026-12-15T10:00:00Z",
                latency={"p95_ms": index},
            )
            store.add(message)

        self.assertEqual(len(store.dashboard()["history"]), MAX_HISTORY)
        self.assertEqual(store.dashboard()["history"][0]["latency"]["p95_ms"], 1)

    def test_renders_all_signal_charts_as_png(self):
        sample = golden_signal(
            "2026-12-15T10:00:00Z",
            latency={"p50_ms": 10, "p95_ms": 20, "p99_ms": 30},
            traffic={"requests_per_second": 4, "responses_per_second": 3},
            errors={"http_error_rate_percent": 2, "boost_error_log_events": 1},
            saturation={
                "host_cpu_percent": 40,
                "server_cpu_percent": 20,
                "host_memory_used_percent": 55,
                "server_memory_percent": 3,
            },
        )
        for signal in ("latency", "traffic", "errors", "saturation"):
            with self.subTest(signal=signal):
                image = render_chart(signal, [sample])
                self.assertTrue(image.startswith(b"\x89PNG\r\n\x1a\n"))

    def test_renders_empty_chart(self):
        image = render_chart("latency", [])
        self.assertTrue(image.startswith(b"\x89PNG\r\n\x1a\n"))


class DashboardPersistenceTests(unittest.IsolatedAsyncioTestCase):
    async def test_websocket_ingest_persists_logs_and_periodic_snapshots(self):
        class FakeWebSocket:
            def __init__(self, messages):
                self.messages = iter(messages)

            async def accept(self):
                pass

            async def receive_text(self):
                try:
                    return next(self.messages)
                except StopIteration:
                    raise WebSocketDisconnect(code=1000) from None

            async def close(self, code, reason):
                self.close_code = code
                self.close_reason = reason

        timestamp = datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")
        messages = [
            {
                "schema_version": 1,
                "type": "resource_sample",
                "observed_at": timestamp,
                "host": {"cpu_percent": 30},
                "server_process": {"cpu_percent_interval": 12},
                "errors": {},
            },
            golden_signal(
                timestamp,
                latency={"p95_ms": 31.5},
                traffic={"requests_per_second": 8.0},
                errors={"http_5xx": 1},
                saturation={"host_cpu_percent": 30},
            ),
            {
                "schema_version": 1,
                "type": "server_log",
                "observed_at": timestamp,
                "record": {"severity": "error", "message": "test failure"},
            },
        ]

        with tempfile.TemporaryDirectory() as directory:
            database_path = os.path.join(directory, "telemetry.sqlite")
            with patch.dict(
                os.environ,
                {"DATABASE_URL": f"sqlite+pysqlite:///{database_path}"},
            ):
                async with server.lifespan(server.app):
                    websocket = FakeWebSocket(
                        [json.dumps(message) for message in messages]
                    )
                    await server.ingest(websocket)
                    health = await server.health()
                    persisted = await asyncio.to_thread(
                        server._database().dashboard_data, 10, 10
                    )

        self.assertEqual(len(persisted["history"]), 1)
        self.assertEqual(health["status"], "ok")
        self.assertEqual(
            health["database"]["tables"],
            {"server_logs": 1, "server_snapshots": 1},
        )
        self.assertEqual(
            persisted["history"][0]["latency"]["p95_ms"], 31.5
        )
        self.assertEqual(
            persisted["latest"]["resource_sample"]["host"]["cpu_percent"], 30
        )
        self.assertEqual(
            persisted["recent_logs"][0]["record"]["severity"], "error"
        )
        self.assertEqual(server.store.active_connections, 0)


if __name__ == "__main__":
    unittest.main()
