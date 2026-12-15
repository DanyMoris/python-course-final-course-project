import os
from pathlib import Path
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from unittest.mock import patch

from database import Database


class DatabaseTests(unittest.TestCase):
    def setUp(self):
        self.database = Database(
            "sqlite+pysqlite:///:memory:",
            snapshot_retention_days=30,
            log_retention_days=7,
        )
        self.database.initialize()
        self.addCleanup(self.database.dispose)

    def test_persists_snapshots_and_logs_for_dashboard(self):
        timestamp = "2026-12-15T10:00:00.000Z"
        signals = {
            "schema_version": 1,
            "type": "golden_signals",
            "observed_at": timestamp,
            "window_seconds": 5,
            "latency": {"p95_ms": 31.5},
            "traffic": {"requests_per_second": 8.0},
            "errors": {"http_5xx": 1},
            "saturation": {"host_cpu_percent": 42.0},
        }
        resource_sample = {
            "schema_version": 1,
            "type": "resource_sample",
            "observed_at": timestamp,
            "host": {"cpu_percent": 42.0},
            "server_process": {"cpu_percent_interval": 12.0},
            "errors": {},
        }
        log_message = {
            "schema_version": 1,
            "type": "server_log",
            "observed_at": timestamp,
            "record": {
                "severity": "info",
                "message": "response sent",
                "data": {"URI": "/api", "code": 200, "response_time": 31.5},
            },
        }

        self.database.save_snapshot(signals, resource_sample)
        self.database.save_log(log_message)

        dashboard = self.database.dashboard_data(10, 10)
        self.assertEqual(dashboard["latest"]["golden_signals"], signals)
        self.assertEqual(dashboard["latest"]["resource_sample"], resource_sample)
        self.assertEqual(dashboard["history"], [signals])
        self.assertEqual(dashboard["recent_logs"][0]["record"], log_message["record"])

    def test_cleanup_deletes_expired_snapshots_and_logs(self):
        now = datetime(2026, 12, 15, tzinfo=timezone.utc)
        old_snapshot_time = now - timedelta(days=31)
        old_log_time = now - timedelta(days=8)
        resource_sample = {
            "schema_version": 1,
            "type": "resource_sample",
            "observed_at": old_snapshot_time.isoformat(),
            "host": {},
            "errors": {},
        }
        self.database.save_snapshot(
            {
                "schema_version": 1,
                "type": "golden_signals",
                "observed_at": old_snapshot_time.isoformat(),
                "latency": {},
                "traffic": {},
                "errors": {},
                "saturation": {},
            },
            resource_sample,
        )
        self.database.save_log(
            {
                "schema_version": 1,
                "type": "server_log",
                "observed_at": old_log_time.isoformat(),
                "record": {"message": "old"},
            }
        )

        deleted_snapshots, deleted_logs = self.database.cleanup_expired(now)

        self.assertEqual((deleted_snapshots, deleted_logs), (1, 1))
        self.assertEqual(self.database.dashboard_data(10, 10)["history"], [])
        self.assertEqual(self.database.dashboard_data(10, 10)["recent_logs"], [])

    def test_rejects_non_positive_retention_periods(self):
        with self.assertRaises(ValueError):
            Database("sqlite+pysqlite:///:memory:", snapshot_retention_days=0)

    def test_health_reports_target_tables_and_row_counts(self):
        self.assertEqual(
            self.database.health()["tables"],
            {"server_logs": 0, "server_snapshots": 0},
        )

    def test_reads_standard_postgres_environment_variables(self):
        environment = {
            "PGHOST": "db.example.test",
            "PGPORT": "5433",
            "PGDATABASE": "course_monitor",
            "PGUSER": "course_user",
            "PGPASSWORD": "test-password",
        }
        with patch.dict(os.environ, environment, clear=True):
            database = Database.from_environment()
        try:
            self.assertEqual(
                database.target,
                {
                    "host": "db.example.test",
                    "port": 5433,
                    "database": "course_monitor",
                    "schema": "public",
                    "source": "individual environment variables",
                    "password_configured": True,
                },
            )
            self.assertIn("course_user", database.engine.url.render_as_string(
                hide_password=True
            ))
            self.assertNotIn(
                "test-password",
                database.engine.url.render_as_string(hide_password=True),
            )
        finally:
            database.dispose()

    def test_explicit_variables_override_stale_database_url(self):
        environment = {
            "DATABASE_URL": "postgresql://old_user@old-host:5432/old_database",
            "DB_HOST": "db.example.test",
            "DB_PORT": "5433",
            "DB_NAME": "course_monitor",
            "DB_USER": "course_user",
            "DB_PASSWORD": "test-password",
        }
        with patch.dict(os.environ, environment, clear=True):
            database = Database.from_environment()
        try:
            self.assertEqual(database.target["host"], "db.example.test")
            self.assertEqual(database.target["database"], "course_monitor")
            self.assertEqual(
                database.target["source"], "individual environment variables"
            )
        finally:
            database.dispose()

    def test_database_url_is_used_when_individual_settings_are_absent(self):
        environment = {
            "DATABASE_URL": "postgresql://url_user:url_pass@db.example.test:5434/url_db"
        }
        with patch.dict(os.environ, environment, clear=True):
            database = Database.from_environment()
        try:
            self.assertEqual(database.target["host"], "db.example.test")
            self.assertEqual(database.target["database"], "url_db")
            self.assertEqual(database.target["source"], "DATABASE_URL")
            self.assertTrue(database.target["password_configured"])
        finally:
            database.dispose()

    def test_reads_postgres_url_from_local_config_file(self):
        with tempfile.TemporaryDirectory() as directory:
            config_file = Path(directory) / "database_url.txt"
            config_file.write_text(
                "postgresql+psycopg://postgres:test%40pass@127.0.0.1:5433/"
                "server_observatory\n",
                encoding="utf-8",
            )
            with patch.dict(os.environ, {}, clear=True):
                database = Database.from_config_file(config_file)
            try:
                self.assertEqual(database.target["host"], "127.0.0.1")
                self.assertEqual(database.target["port"], 5433)
                self.assertEqual(
                    database.target["database"], "server_observatory"
                )
                self.assertEqual(
                    database.target["source"], "database_url.txt"
                )
                self.assertEqual(
                    database.engine.url.password, "test@pass"
                )
            finally:
                database.dispose()

    def test_rejects_empty_database_url_file(self):
        with tempfile.TemporaryDirectory() as directory:
            config_file = Path(directory) / "database_url.txt"
            config_file.write_text("  \n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "is empty"):
                Database.from_config_file(config_file)


if __name__ == "__main__":
    unittest.main()
