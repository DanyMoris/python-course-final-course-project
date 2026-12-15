import unittest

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


if __name__ == "__main__":
    unittest.main()
