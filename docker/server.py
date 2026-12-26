#!/usr/bin/env python3
"""Localhost UI for parameterized Docker firmware builds."""
from __future__ import annotations

import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlparse

from custom_build import BOARDS, build, load_config, validate

ROOT = Path(__file__).resolve().parent
OUT = Path(
    os.environ.get("PARETO_OUT")
    or (Path(os.environ.get("PARETO_ROOT", ROOT.parent)) / "docker" / "out")
)
STATE = {"busy": False, "log": "", "image": None, "error": None}
LOCK = threading.Lock()


def append_log(text: str) -> None:
    with LOCK:
        STATE["log"] += text
        if not text.endswith("\n"):
            STATE["log"] += "\n"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt: str, *args) -> None:
        print("[ui]", fmt % args)

    def _send(self, code: int, body: bytes, content_type: str) -> None:
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _json(self, code: int, payload: dict) -> None:
        self._send(code, json.dumps(payload).encode("utf-8"), "application/json")

    def do_GET(self) -> None:  # noqa: N802
        path = urlparse(self.path).path
        if path in ("/", "/index.html"):
            html = (ROOT / "ui" / "index.html").read_bytes()
            self._send(200, html, "text/html; charset=utf-8")
            return
        if path == "/api/boards":
            payload = {
                env: {
                    "slug": board["slug"],
                    "chip": board["chip"],
                    "flash_mb": board["flash_mb"],
                    "tas": board["tas"],
                    "defaults": board["defaults"],
                }
                for env, board in BOARDS.items()
            }
            self._json(200, payload)
            return
        if path == "/api/status":
            with LOCK:
                self._json(200, dict(STATE))
            return
        if path.startswith("/out/"):
            name = Path(path).name
            target = OUT / name
            if not target.is_file():
                self._json(404, {"error": "not found"})
                return
            data = target.read_bytes()
            ctype = "application/octet-stream"
            self._send(200, data, ctype)
            return
        self._json(404, {"error": "not found"})

    def do_POST(self) -> None:  # noqa: N802
        path = urlparse(self.path).path
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b"{}"
        try:
            payload = json.loads(raw.decode("utf-8"))
        except json.JSONDecodeError:
            self._json(400, {"error": "invalid JSON"})
            return

        if path == "/api/validate":
            try:
                cfg = load_config_from_payload(payload)
            except SystemExit as exc:
                self._json(400, {"error": str(exc)})
                return
            errors, warnings = validate(cfg)
            self._json(200 if not errors else 400, {"errors": errors, "warnings": warnings, "config": cfg})
            return

        if path == "/api/build":
            with LOCK:
                if STATE["busy"]:
                    self._json(409, {"error": "a build is already running"})
                    return
                STATE.update({"busy": True, "log": "", "image": None, "error": None})
            try:
                cfg = load_config_from_payload(payload)
            except SystemExit as exc:
                with LOCK:
                    STATE.update({"busy": False, "error": str(exc)})
                self._json(400, {"error": str(exc)})
                return
            errors, warnings = validate(cfg)
            if errors:
                with LOCK:
                    STATE.update({"busy": False, "error": "; ".join(errors), "log": "\n".join(errors)})
                self._json(400, {"errors": errors, "warnings": warnings})
                return
            thread = threading.Thread(target=run_build, args=(cfg,), daemon=True)
            thread.start()
            self._json(202, {"started": True, "warnings": warnings})
            return

        self._json(404, {"error": "not found"})


def load_config_from_payload(payload: dict) -> dict:
    tmp = ROOT / "out" / "_request.json"
    tmp.parent.mkdir(parents=True, exist_ok=True)
    tmp.write_text(json.dumps(payload), encoding="utf-8")
    return load_config(tmp)


def run_build(cfg: dict) -> None:
    append_log("starting build")
    try:
        image = build(cfg, OUT)
        with LOCK:
            STATE["image"] = image.name
            STATE["busy"] = False
        append_log(f"done {image.name}")
    except Exception as exc:  # noqa: BLE001
        with LOCK:
            STATE["busy"] = False
            STATE["error"] = str(exc)
        append_log(f"failed: {exc}")


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    server = ThreadingHTTPServer(("0.0.0.0", 8080), Handler)
    print("Pareto Amp custom builder: http://127.0.0.1:8080/", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
