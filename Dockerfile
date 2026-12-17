FROM python:3.12-slim-bookworm AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
    && rm -rf /var/lib/apt/lists/*

RUN python -m venv /opt/conan-venv
ENV PATH="/opt/conan-venv/bin:${PATH}"
RUN pip install --no-cache-dir "conan>=2,<3"

WORKDIR /app
COPY cpp/conanfile.txt /app/conanfile.txt
COPY cpp/CMakeLists.txt /app/CMakeLists.txt
COPY cpp/src /app/src
COPY cpp/data /app/data
COPY cpp/static /app/static

RUN mkdir -p /app/cmake-build-release \
    && cd /app/cmake-build-release \
    && conan profile detect \
    && conan install .. --build=missing -s build_type=Release \
    && cmake -DCMAKE_TOOLCHAIN_FILE=conan_toolchain.cmake \
        -DCMAKE_BUILD_TYPE=Release .. \
    && cmake --build . --parallel

FROM python:3.12-slim-bookworm AS run

RUN apt-get update && apt-get install -y --no-install-recommends \
        bash \
        libstdc++6 \
        procps \
        util-linux \
    && rm -rf /var/lib/apt/lists/*

RUN groupadd --system monitor \
    && useradd --system --gid monitor --create-home --home-dir /home/monitor \
        --shell /usr/sbin/nologin monitor \
    && mkdir -p /app/python /app/cmake-build-debug /var/lib/game_server /run/secrets \
    && touch /var/lib/game_server/game_state.json \
    && chown -R monitor:monitor /var/lib/game_server

WORKDIR /app
COPY --from=build /app/cmake-build-release/game_server /app/cmake-build-debug/game_server
COPY cpp/data /app/data
COPY cpp/static /app/static

COPY collector.py database.py server.py __init__.py monitoring_server.sh docker-entrypoint.sh requirements.txt /app/python/
COPY static /app/python/static
RUN python -m venv /app/python/.venv \
    && /app/python/.venv/bin/pip install --no-cache-dir -r /app/python/requirements.txt \
    && chmod 0755 /app/python/monitoring_server.sh /app/python/docker-entrypoint.sh

ENV SOLUTION_DIR=/app \
    BUILD_DIR=/app/cmake-build-debug \
    GAME_STATE_JSON=/var/lib/game_server/game_state.json \
    HOME=/home/monitor \
    MPLCONFIGDIR=/tmp/matplotlib \
    DASHBOARD_BIND_HOST=0.0.0.0 \
    DASHBOARD_PORT=8000

VOLUME ["/var/lib/game_server"]
EXPOSE 8000 8080
ENTRYPOINT ["/app/python/docker-entrypoint.sh"]
