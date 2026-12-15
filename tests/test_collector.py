import asyncio
import json
import unittest

from collector import (
    GoldenSignalsWindow,
    calculate_cpu_percent,
    calculate_process_cpu_percent,
    forward_messages,
    make_log_message,
    parse_cpu_counters,
    parse_free_output,
    parse_process_cpu_ticks,
    parse_process_output,
)


class CollectorParsingTests(unittest.TestCase):
    def test_parse_free_output(self):
        output = """\
               total        used        free      shared  buff/cache   available
Mem:     16000000000  4000000000  8000000000   100000000  4000000000 11000000000
Swap:     2000000000           0  2000000000
"""
        self.assertEqual(
            parse_free_output(output),
            {
                "total": 16_000_000_000,
                "used": 4_000_000_000,
                "free": 8_000_000_000,
                "shared": 100_000_000,
                "buff_cache": 4_000_000_000,
                "available": 11_000_000_000,
                "swap_total": 2_000_000_000,
                "swap_used": 0,
                "swap_free": 2_000_000_000,
            },
        )

    def test_calculates_system_cpu_usage_from_counter_deltas(self):
        previous = parse_cpu_counters("cpu  100 0 50 850 0 0 0 0\n")
        current = parse_cpu_counters("cpu  150 0 70 880 0 0 0 0\n")
        self.assertEqual(calculate_cpu_percent(previous, current), 70.0)
        self.assertIsNone(calculate_cpu_percent(None, current))

    def test_parse_process_output_converts_memory_to_bytes(self):
        process = parse_process_output("123 2.5 1.2 1024 4096 00:01:23 game_server")
        self.assertEqual(process["pid"], 123)
        self.assertEqual(process["cpu_percent_since_start"], 2.5)
        self.assertEqual(process["rss_bytes"], 1_048_576)
        self.assertEqual(process["virtual_memory_bytes"], 4_194_304)
        self.assertEqual(process["name"], "game_server")

    def test_process_cpu_interval_uses_process_tick_delta(self):
        self.assertEqual(
            calculate_process_cpu_percent((100, 10.0), (150, 12.0), 100),
            25.0,
        )
        self.assertIsNone(calculate_process_cpu_percent(None, (150, 12.0), 100))

    def test_parse_process_cpu_ticks_handles_spaces_in_process_name(self):
        stat = "123 (game server) S " + " ".join(
            ["0"] * 10 + ["250", "50"] + ["0"] * 10
        )
        self.assertEqual(parse_process_cpu_ticks(stat), 300)

    def test_malformed_log_line_is_forwarded_with_original_text(self):
        message = make_log_message("{not json}\n")
        self.assertEqual(message["type"], "server_log")
        self.assertIsNone(message["record"])
        self.assertEqual(message["raw"], "{not json}")
        self.assertTrue(message["parse_error"])

    def test_json_log_record_is_wrapped(self):
        message = make_log_message('{"message":"response sent"}\n')
        self.assertEqual(message["type"], "server_log")
        self.assertEqual(message["record"], {"message": "response sent"})
        self.assertEqual(message["schema_version"], 1)

    def test_golden_signals_track_latency_traffic_errors_and_saturation(self):
        window = GoldenSignalsWindow()
        window.record(
            {
                "type": "server_log",
                "record": {
                    "message": "request received",
                    "data": {"URI": "/api"},
                },
            }
        )
        for response_time, status_code in ((10, 200), (20, 500)):
            window.record(
                {
                    "type": "server_log",
                    "record": {
                        "message": "response sent",
                        "data": {
                            "response_time": response_time,
                            "code": status_code,
                        },
                    },
                }
            )
        window.record(
            {
                "type": "server_log",
                "record": {
                    "severity": "error",
                    "message": "network failure",
                    "data": {"code": 500},
                },
            }
        )

        resource_sample = {
            "host": {
                "cpu_percent": 42.5,
                "memory_bytes": {"total": 1000, "used": 250},
            },
            "server_process": {
                "cpu_percent_interval": 12.5,
                "memory_percent": 3.0,
            },
        }
        metrics = window.snapshot(resource_sample, 25, 100)

        self.assertEqual(metrics["latency"]["mean_ms"], 15.0)
        self.assertEqual(metrics["latency"]["p95_ms"], 19.5)
        self.assertEqual(metrics["traffic"]["requests_received"], 1)
        self.assertEqual(metrics["traffic"]["responses_sent"], 2)
        self.assertEqual(metrics["errors"]["http_5xx"], 1)
        self.assertEqual(metrics["errors"]["http_error_rate_percent"], 50.0)
        self.assertEqual(metrics["errors"]["boost_error_log_events"], 1)
        self.assertEqual(metrics["saturation"]["host_cpu_percent"], 42.5)
        self.assertEqual(metrics["saturation"]["host_memory_used_percent"], 25.0)
        self.assertEqual(
            metrics["saturation"]["collector_queue_utilization_percent"], 25.0
        )

    def test_golden_signals_use_null_for_empty_latency_and_error_rate(self):
        metrics = GoldenSignalsWindow().snapshot(
            {
                "host": {"memory_bytes": {"total": 0, "used": 0}},
                "server_process": None,
            },
            0,
            100,
        )
        self.assertIsNone(metrics["latency"]["p95_ms"])
        self.assertIsNone(metrics["errors"]["http_error_rate_percent"])
        self.assertIsNone(metrics["saturation"]["host_memory_used_percent"])

    def test_fatal_severity_is_counted_as_an_error(self):
        window = GoldenSignalsWindow()
        window.record(
            {
                "type": "server_log",
                "record": {
                    "severity": "fatal",
                    "message": "critical failure",
                    "data": {},
                },
            }
        )
        metrics = window.snapshot(
            {
                "host": {"memory_bytes": {}},
                "server_process": None,
            },
            0,
            1,
        )
        self.assertEqual(metrics["errors"]["boost_error_log_events"], 1)


class WebSocketForwardingTests(unittest.IsolatedAsyncioTestCase):
    async def test_forwards_a_json_message_to_websocket(self):
        import websockets

        received = []

        async def receive_messages(socket):
            async for message in socket:
                received.append(json.loads(message))

        async with websockets.serve(receive_messages, "127.0.0.1", 0) as server:
            port = server.sockets[0].getsockname()[1]
            queue = asyncio.Queue()
            message = {"schema_version": 1, "type": "server_log"}
            await queue.put(message)
            await queue.put(None)

            await asyncio.wait_for(
                forward_messages(queue, f"ws://127.0.0.1:{port}"),
                timeout=5,
            )

        self.assertEqual(received, [message])


if __name__ == "__main__":
    unittest.main()
