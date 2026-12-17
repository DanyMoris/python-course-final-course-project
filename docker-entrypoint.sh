#!/usr/bin/env bash
set -euo pipefail

database_url_file="/run/secrets/database_url.txt"
if [[ -e "$database_url_file" ]]; then
    if [[ ! -r "$database_url_file" || ! -s "$database_url_file" ]]; then
        echo "Database URL secret is empty or unreadable: $database_url_file" >&2
        exit 1
    fi
    DATABASE_URL="$(<"$database_url_file")"
    export DATABASE_URL
fi

exec setpriv \
    --reuid=monitor \
    --regid=monitor \
    --init-groups \
    -- /app/python/monitoring_server.sh
