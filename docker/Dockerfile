# Standalone PlatformIO runtime for official and custom Pareto Amp images.
# The firmware tree is baked in at /src so a pull is enough to open the UI
# and compile. Pin the same Core version as CI. The ESP-IDF platform is
# pinned in pareto-amp/platformio.ini (pioarduino 55.03.37 / IDF 5.5.2).
# Published as ghcr.io/geelenaudio/paretoamp-builder.
FROM python:3.11-bookworm

LABEL org.opencontainers.image.title="Pareto Amp custom firmware builder" \
      org.opencontainers.image.description="Standalone PlatformIO runtime and pin-out UI for Pareto Amp" \
      org.opencontainers.image.source="https://github.com/geelenaudio/paretoamp" \
      org.opencontainers.image.licenses=GPL-3.0-or-later

RUN apt-get update \
    && apt-get install -y --no-install-recommends git ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && pip install --no-cache-dir "platformio==6.1.19"

WORKDIR /src
ENV PLATFORMIO_CORE_DIR=/pio
ENV PIO=/usr/local/bin/pio
ENV PARETO_ROOT=/src
ENV PARETO_OUT=/out

COPY COPYING /src/COPYING
COPY pareto-amp /src/pareto-amp
COPY docker/custom_build.py docker/server.py docker/entrypoint.py /opt/pareto-builder/
COPY docker/ui /opt/pareto-builder/ui
COPY docker/examples /opt/pareto-builder/examples
RUN mkdir -p /out /pio /src/docker/out

EXPOSE 8080
ENTRYPOINT ["python3", "/opt/pareto-builder/entrypoint.py"]
