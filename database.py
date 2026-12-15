"""PostgreSQL persistence for server snapshots and log records."""

from datetime import datetime, timedelta, timezone
import logging
import math
import os
from pathlib import Path
from typing import Any

from sqlalchemy import (
    DateTime,
    Float,
    Index,
    Integer,
    JSON,
    String,
    Text,
    create_engine,
    delete,
    select,
)
from sqlalchemy.engine import URL, make_url
from sqlalchemy.orm import DeclarativeBase, Mapped, mapped_column, sessionmaker


logger = logging.getLogger(__name__)


class Base(DeclarativeBase):
    pass


class ServerSnapshot(Base):
    __tablename__ = "server_snapshots"
    __table_args__ = (Index("ix_server_snapshots_captured_at", "captured_at"),)

    id: Mapped[int] = mapped_column(Integer, primary_key=True)
    captured_at: Mapped[datetime] = mapped_column(
        DateTime(timezone=True), nullable=False
    )
    window_seconds: Mapped[float | None] = mapped_column(Float)
    resource_sample: Mapped[dict[str, Any]] = mapped_column(JSON, nullable=False)
    latency: Mapped[dict[str, Any]] = mapped_column(JSON, nullable=False)
    traffic: Mapped[dict[str, Any]] = mapped_column(JSON, nullable=False)
    errors: Mapped[dict[str, Any]] = mapped_column(JSON, nullable=False)
    saturation: Mapped[dict[str, Any]] = mapped_column(JSON, nullable=False)


class ServerLog(Base):
    __tablename__ = "server_logs"
    __table_args__ = (
        Index("ix_server_logs_observed_at", "observed_at"),
        Index("ix_server_logs_severity_observed_at", "severity", "observed_at"),
    )

    id: Mapped[int] = mapped_column(Integer, primary_key=True)
    observed_at: Mapped[datetime] = mapped_column(
        DateTime(timezone=True), nullable=False
    )
    severity: Mapped[str | None] = mapped_column(String(32))
    event: Mapped[str | None] = mapped_column(String(256))
    message: Mapped[str | None] = mapped_column(Text)
    uri: Mapped[str | None] = mapped_column(String(2048))
    method: Mapped[str | None] = mapped_column(String(32))
    status_code: Mapped[int | None] = mapped_column(Integer)
    response_time_ms: Mapped[float | None] = mapped_column(Float)
    record: Mapped[dict[str, Any] | None] = mapped_column(JSON)
    raw: Mapped[str | None] = mapped_column(Text)
    parse_error: Mapped[str | None] = mapped_column(Text)


class Database:
    def __init__(
        self,
        database_url: str | URL,
        snapshot_retention_days: int = 30,
        log_retention_days: int = 7,
    ) -> None:
        if snapshot_retention_days <= 0 or log_retention_days <= 0:
            raise ValueError("retention periods must be greater than zero")
        self.snapshot_retention_days = snapshot_retention_days
        self.log_retention_days = log_retention_days
        self.engine = create_engine(database_url, pool_pre_ping=True)
        self.sessions = sessionmaker(self.engine, expire_on_commit=False)
        self.connection_source = "connection URL"

    @property
    def target(self) -> dict[str, Any]:
        url = self.engine.url
        return {
            "host": url.host or "local socket",
            "port": url.port,
            "database": url.database,
            "schema": url.query.get("currentSchema")
            or url.query.get("search_path")
            or "public",
            "source": self.connection_source,
            "password_configured": bool(url.password),
        }

    @classmethod
    def from_environment(cls) -> "Database":
        database_url = os.getenv("DATABASE_URL")
        individual_variables = (
            "DB_HOST",
            "DB_PORT",
            "DB_NAME",
            "DB_USER",
            "DB_PASSWORD",
            "PGHOST",
            "PGPORT",
            "PGDATABASE",
            "PGUSER",
            "PGPASSWORD",
            "POSTGRES_HOST",
            "POSTGRES_PORT",
            "POSTGRES_DB",
            "POSTGRES_USER",
            "POSTGRES_PASSWORD",
        )
        has_individual_settings = any(
            os.getenv(name) is not None for name in individual_variables
        )
        if database_url and not has_individual_settings:
            parsed_url = make_url(database_url)
            if parsed_url.drivername == "postgresql":
                database_url = parsed_url.set(drivername="postgresql+psycopg")
            database = cls(
                database_url,
                snapshot_retention_days=int(
                    os.getenv("SNAPSHOT_RETENTION_DAYS", "30")
                ),
                log_retention_days=int(os.getenv("LOG_RETENTION_DAYS", "7")),
            )
            database.connection_source = "DATABASE_URL"
            return database

        if database_url and has_individual_settings:
            logger.warning(
                "Both DATABASE_URL and individual PostgreSQL variables are set; "
                "using individual PostgreSQL variables"
            )

        database = cls(
            URL.create(
                "postgresql+psycopg",
                username=os.getenv(
                    "DB_USER",
                    os.getenv("PGUSER", os.getenv("POSTGRES_USER", "postgres")),
                ),
                password=os.getenv(
                    "DB_PASSWORD",
                    os.getenv("PGPASSWORD", os.getenv("POSTGRES_PASSWORD")),
                ),
                host=os.getenv(
                    "DB_HOST",
                    os.getenv("PGHOST", os.getenv("POSTGRES_HOST", "127.0.0.1")),
                ),
                port=int(
                    os.getenv(
                        "DB_PORT",
                        os.getenv("PGPORT", os.getenv("POSTGRES_PORT", "5433")),
                    )
                ),
                database=os.getenv(
                    "DB_NAME",
                    os.getenv(
                        "PGDATABASE",
                        os.getenv("POSTGRES_DB", "server_observatory"),
                    ),
                ),
            ),
            snapshot_retention_days=int(
                os.getenv("SNAPSHOT_RETENTION_DAYS", "30")
            ),
            log_retention_days=int(os.getenv("LOG_RETENTION_DAYS", "7")),
        )
        database.connection_source = (
            "individual environment variables"
            if has_individual_settings
            else "default settings"
        )
        return database

    @classmethod
    def from_config_file(
        cls, config_file: str | Path | None = None
    ) -> "Database":
        path = (
            Path(config_file)
            if config_file is not None
            else Path(__file__).resolve().with_name("database_url.txt")
        )
        if not path.exists():
            return cls.from_environment()

        database_url = path.read_text(encoding="utf-8").strip()
        if not database_url:
            raise ValueError(f"Database URL file is empty: {path}")

        parsed_url = make_url(database_url)
        if parsed_url.drivername == "postgresql":
            parsed_url = parsed_url.set(drivername="postgresql+psycopg")
        if parsed_url.drivername != "postgresql+psycopg":
            raise ValueError(
                f"Expected a PostgreSQL psycopg URL in {path}, "
                f"got driver {parsed_url.drivername!r}"
            )

        database = cls(
            parsed_url,
            snapshot_retention_days=int(
                os.getenv("SNAPSHOT_RETENTION_DAYS", "30")
            ),
            log_retention_days=int(os.getenv("LOG_RETENTION_DAYS", "7")),
        )
        database.connection_source = path.name
        return database

    def initialize(self) -> list[str]:
        Base.metadata.create_all(self.engine)
        from sqlalchemy import inspect

        schema = self.target["schema"]
        tables = inspect(self.engine).get_table_names(
            schema=None if schema == "public" else schema
        )
        expected_tables = set(Base.metadata.tables)
        missing_tables = expected_tables.difference(tables)
        if missing_tables:
            raise RuntimeError(
                "Database initialization did not create expected tables: "
                + ", ".join(sorted(missing_tables))
            )
        return sorted(expected_tables)

    def health(self) -> dict[str, Any]:
        from sqlalchemy import func, inspect

        with self.engine.connect() as connection:
            connection.exec_driver_sql("SELECT 1")
            schema = self.target["schema"]
            inspector = inspect(connection)
            table_names = inspector.get_table_names(
                schema=None if schema == "public" else schema
            )
            counts = {
                name: connection.scalar(
                    select(func.count()).select_from(
                        Base.metadata.tables[name]
                    )
                )
                for name in sorted(Base.metadata.tables)
                if name in table_names
            }
        return {
            "connected": True,
            **self.target,
            "tables": counts,
        }

    def dispose(self) -> None:
        self.engine.dispose()

    def save_log(self, message: dict[str, Any]) -> None:
        record = message.get("record")
        if not isinstance(record, dict):
            record = None
        data = record.get("data") if record else None
        if not isinstance(data, dict):
            data = {}

        with self.sessions.begin() as session:
            session.add(
                ServerLog(
                    observed_at=parse_timestamp(message["observed_at"]),
                    severity=_text(record.get("severity")) if record else None,
                    event=_text(record.get("message")) if record else None,
                    message=_text(data.get("message")),
                    uri=_text(data.get("URI") or data.get("uri")),
                    method=_text(data.get("method")),
                    status_code=_integer(data.get("code")),
                    response_time_ms=_number(data.get("response_time")),
                    record=record,
                    raw=_text(message.get("raw")),
                    parse_error=_text(message.get("parse_error")),
                )
            )

    def save_snapshot(
        self,
        golden_signals: dict[str, Any],
        resource_sample: dict[str, Any],
    ) -> None:
        with self.sessions.begin() as session:
            session.add(
                ServerSnapshot(
                    captured_at=parse_timestamp(golden_signals["observed_at"]),
                    window_seconds=_number(golden_signals.get("window_seconds")),
                    resource_sample=resource_sample,
                    latency=_section(golden_signals, "latency"),
                    traffic=_section(golden_signals, "traffic"),
                    errors=_section(golden_signals, "errors"),
                    saturation=_section(golden_signals, "saturation"),
                )
            )

    def latest_snapshot_at(self) -> datetime | None:
        with self.sessions() as session:
            return session.scalar(
                select(ServerSnapshot.captured_at)
                .order_by(ServerSnapshot.captured_at.desc())
                .limit(1)
            )

    def dashboard_data(
        self, history_limit: int, log_limit: int
    ) -> dict[str, Any]:
        with self.sessions() as session:
            snapshots = list(
                session.scalars(
                    select(ServerSnapshot)
                    .order_by(ServerSnapshot.captured_at.desc())
                    .limit(history_limit)
                )
            )
            logs = list(
                session.scalars(
                    select(ServerLog)
                    .order_by(ServerLog.observed_at.desc(), ServerLog.id.desc())
                    .limit(log_limit)
                )
            )
        snapshots.reverse()
        history = [_snapshot_metrics(snapshot) for snapshot in snapshots]
        latest = (
            {
                "golden_signals": history[-1],
                "resource_sample": snapshots[-1].resource_sample,
            }
            if snapshots
            else {}
        )
        return {
            "latest": latest,
            "history": history,
            "recent_logs": [_log_message(log) for log in logs],
        }

    def cleanup_expired(self, now: datetime | None = None) -> tuple[int, int]:
        current_time = now or datetime.now(timezone.utc)
        snapshot_cutoff = current_time - timedelta(days=self.snapshot_retention_days)
        log_cutoff = current_time - timedelta(days=self.log_retention_days)
        with self.sessions.begin() as session:
            deleted_snapshots = session.execute(
                delete(ServerSnapshot).where(
                    ServerSnapshot.captured_at < snapshot_cutoff
                )
            ).rowcount
            deleted_logs = session.execute(
                delete(ServerLog).where(ServerLog.observed_at < log_cutoff)
            ).rowcount
        return deleted_snapshots or 0, deleted_logs or 0


def parse_timestamp(value: str) -> datetime:
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except (AttributeError, ValueError) as error:
        raise ValueError("observed_at must be an ISO 8601 timestamp") from error
    if parsed.tzinfo is None:
        raise ValueError("observed_at must include a timezone")
    return parsed.astimezone(timezone.utc)


def _section(message: dict[str, Any], name: str) -> dict[str, Any]:
    section = message.get(name)
    return section if isinstance(section, dict) else {}


def _number(value: Any) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    return number if math.isfinite(number) else None


def _integer(value: Any) -> int | None:
    if isinstance(value, bool) or not isinstance(value, int):
        return None
    return value


def _text(value: Any) -> str | None:
    return value if isinstance(value, str) else None


def _isoformat(value: datetime) -> str:
    if value.tzinfo is None:
        value = value.replace(tzinfo=timezone.utc)
    return value.astimezone(timezone.utc).isoformat(timespec="milliseconds").replace(
        "+00:00", "Z"
    )


def _snapshot_metrics(snapshot: ServerSnapshot) -> dict[str, Any]:
    return {
        "schema_version": 1,
        "type": "golden_signals",
        "observed_at": _isoformat(snapshot.captured_at),
        "window_seconds": snapshot.window_seconds,
        "latency": snapshot.latency,
        "traffic": snapshot.traffic,
        "errors": snapshot.errors,
        "saturation": snapshot.saturation,
    }


def _log_message(log: ServerLog) -> dict[str, Any]:
    return {
        "schema_version": 1,
        "type": "server_log",
        "observed_at": _isoformat(log.observed_at),
        "record": log.record,
        "raw": log.raw,
        "parse_error": log.parse_error,
    }
