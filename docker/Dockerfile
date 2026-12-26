# Local PlatformIO runtime for official and custom Pareto Amp images.
# Pin the same Core version as CI. The ESP-IDF platform is pinned in
# pareto-amp/platformio.ini (pioarduino 55.03.37 / IDF 5.5.2).
# Published as ghcr.io/geelenaudio/paretoamp-builder.
FROM python:3.11-bookworm

LABEL org.opencontainers.image.title="Pareto Amp custom firmware builder" \
      org.opencontainers.image.description="PlatformIO runtime and pin-out UI for Pareto Amp" \
      org.opencontainers.image.source="https://github.com/geelenaudio/paretoamp" \
      org.opencontainers.image.licenses="GPL-3.0-or-later"

RUN apt-get update \
    && apt-get install -y --no-install-recommends git ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && pip install --no-cache-dir "platformio==6.1.19"

WORKDIR /src
ENV PLATFORMIO_CORE_DIR=/pio
ENV PIO=/usr/local/bin/pio
ENV PARETO_ROOT=/src

COPY docker/custom_build.py docker/server.py docker/entrypoint.py /opt/pareto-builder/
COPY docker/ui /opt/pareto-builder/ui

EXPOSE 8080
ENTRYPOINT ["python3", "/opt/pareto-builder/entrypoint.py"]
