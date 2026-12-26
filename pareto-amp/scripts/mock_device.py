#!/usr/bin/env python3
"""Standalone mock of the Pareto Amp Web UI and device API.

Serves `web/` with SPA fallback and a mutable in-memory device so every
page can render real-looking data without hardware.

    python3 scripts/mock_device.py
    # browse http://127.0.0.1:8080
"""

from __future__ import annotations

import argparse
import json
import mimetypes
import threading
import time
from copy import deepcopy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

ROOT = Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
STARTED = time.time()


def load_setup_html() -> bytes:
    cpp = (ROOT / "src" / "idf_http_server.cpp").read_text(encoding="utf-8")
    marker = 'static const char SETUP_HTML[] = R"raw('
    start = cpp.index(marker) + len(marker)
    end = cpp.index(')raw";', start)
    return cpp[start:end].encode("utf-8")


DEFAULT_LED_PROTO_COLORS = {
    "spotify": "#2b9800",
    "airplay": "#004bbe",
    "dlna": "#6300c6",
    "snapclient": "#c55000",
    "usb": "#c09800",
    "muted": "#c40000",
}

DEFAULT_BANDS = [
    {"freq": 60, "gain_db": 3.0, "q": 1.00, "type": "bell", "slope_db_oct": 12},
    {"freq": 200, "gain_db": -1.5, "q": 1.20, "type": "bell", "slope_db_oct": 12},
    {"freq": 1000, "gain_db": 0.0, "q": 1.20, "type": "bell", "slope_db_oct": 12},
    {"freq": 4000, "gain_db": 2.0, "q": 0.90, "type": "bell", "slope_db_oct": 12},
    {"freq": 8000, "gain_db": 2.0, "q": 0.80, "type": "high_shelf", "slope_db_oct": 12},
    {"freq": 12000, "gain_db": 1.0, "q": 0.80, "type": "bell", "slope_db_oct": 12},
]


def proto(v=100, muted=False, init=-1, step=3, idle=None, zero=False):
    out = {"v": v, "muted": muted, "init": init, "enc_step": step, "zero_is_mute": zero}
    if idle is not None:
        out["idle_disconnect_s"] = idle
    return out


class MockDevice:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.version = 1
        self.state_subs: list = []
        self.log_subs: list = []
        self.pin = "1234"
        self.presets = [
            {"index": i, "name": f"Preset {i + 1}", "saved": False} for i in range(10)
        ]
        living = deepcopy(DEFAULT_BANDS)
        living[0]["gain_db"] = 4.0
        night = deepcopy(DEFAULT_BANDS)
        night[0]["gain_db"] = -2.0
        night[4]["gain_db"] = 0.0
        self.presets[0] = {
            "index": 0,
            "name": "Living room",
            "saved": True,
            "bands": living,
            "band_count": 6,
            "channel_mode": "ganged",
        }
        self.presets[1] = {
            "index": 1,
            "name": "Late night",
            "saved": True,
            "bands": night,
            "band_count": 6,
            "channel_mode": "ganged",
        }
        self.last_wifi_validate = None
        self.state = self._fresh_state()
        self.logs = [
            {"t": 1200, "line": "I (1200) wifi: connected to home-5g"},
            {"t": 1800, "line": "I (1800) snapclient: connected to 10.0.80.34:1704"},
            {"t": 2400, "line": "I (2400) audio: pipeline running 48000 Hz"},
            {"t": 3100, "line": "W (3100) wifi: RSSI dropped to -71 dBm"},
            {"t": 4200, "line": "I (4200) httpd: GET /api/state"},
        ]

    def _fresh_state(self) -> dict:
        bands = deepcopy(DEFAULT_BANDS)
        return {
            "device_name": "Living Room Amp",
            "identity": {
                "device_name": "Living Room Amp",
                "hostname": "living-room",
                "hostname_custom": True,
                "mdns": {
                    "hostname": "living-room",
                    "instance": "Living Room Amp",
                    "url": "http://living-room.local/",
                },
            },
            "firmware": "mock-0.4.0",
            "mode": "usb",
            "supports_bt": False,
            "supports_usb": True,
            "supports_airplay": True,
            "airplay_version": 2,
            "supports_spotify": True,
            "auto_switch": True,
            "usb_auto_switch": True,
            "mixer": {"airplay": True, "dlna": True, "spotify": True, "snapclient": True},
            "active_owner": "usb",
            "arb_grace_ms": 4000,
            "voice_feedback": True,
            "audio_stats_log": False,
            "uart_logs": False,
            "knob_logs": False,
            "_v": 1,
            "volume": {
                "l": 62,
                "r": 62,
                "muted": False,
                "mode": "software",
                "active_protocol": "usb",
                "enc_double_click_ms": 400,
                "enc_hold_ms": 401,
                "enc_tap_actions": {"double": "pause", "triple": "next", "quad": "prev"},
                "enc_step_master": 3,
                "protocols": {
                    "snapclient": proto(idle=1),
                    "airplay": proto(idle=120),
                    "spotify": proto(zero=True, idle=1),
                    "dlna": proto(),
                    "usb": proto(step=2),
                },
            },
            "channels": {"stereo_mono": "stereo", "l_on": True, "r_on": True},
            "led": {
                "present": True,
                "count": 12,
                "phase": "user",
                "color_mode": "protocol",
                "pattern": "static",
                "color": "#ff8800",
                "brightness": 40,
                "active_state": "usb",
                "active_color": "#3aa0ff",
                "protocol_colors": deepcopy(DEFAULT_LED_PROTO_COLORS),
            },
            "snapcast": {"host": "10.0.80.34", "port": 1704, "connected": True},
            "dlna": {"enabled": True, "name": "Living Room Amp"},
            "wifi": {"power_save": "none", "ap_auto_reconnect": True, "state": "idle"},
            "bluetooth": {"connected": False, "discoverable": False, "window_ms_left": 0},
            "usb": {"connected": True, "streaming": True, "rate_hz": 48000},
            "test_tone": {
                "freq_hz": 1000,
                "amp_db": -18,
                "pan": 0,
                "mode": 0,
                "sweep_s": 10,
                "sweep_lo_hz": 20,
                "sweep_hi_hz": 20000,
                "dual_f2_hz": 19000,
            },
            "eq": {
                "enabled": True,
                "band_count": 6,
                "max_bands": 10,
                "backend": "software",
                "supports_split": False,
                "channel_mode": "ganged",
                "bands": bands,
                "headroom": {"mode": "auto", "manual_db": 0, "auto_db": -2.3},
                "active_slot": 0,
            },
        }

    def bump(self) -> dict:
        self.version += 1
        self.state["_v"] = self.version
        snap = deepcopy(self.state)
        dead = []
        for q in self.state_subs:
            try:
                q.append(snap)
            except Exception:
                dead.append(q)
        for q in dead:
            if q in self.state_subs:
                self.state_subs.remove(q)
        return snap

    def snapshot(self) -> dict:
        with self.lock:
            return deepcopy(self.state)

    def metrics(self, audio=True) -> dict:
        up = int(time.time() - STARTED) + 3725
        body = {
            "uptime_s": up,
            "free_heap": 148320,
            "min_free_heap": 102400,
            "free_psram": 6291456,
            "wifi": {
                "connected": True,
                "ssid": "home-5g",
                "rssi": -58,
                "channel": 36,
                "ip": "10.0.80.41",
            },
            "cpu": {"core0_pct": 14, "core1_pct": 31},
        }
        if audio:
            streaming = self.state.get("usb", {}).get("streaming") or self.state["mode"] == "test_tone"
            peak = -12.4 if streaming else -90.0
            body["audio"] = {
                "out": {
                    "peak_l_db": peak,
                    "peak_r_db": peak - 0.6,
                    "rms_l_db": peak - 5.5,
                    "rms_r_db": peak - 5.8,
                },
                "engine": {
                    "underruns": 0,
                    "overflows": 0,
                    "i2s_err": 0,
                    "fill_frames": 22050 if streaming else 0,
                    "capacity_frames": 88200,
                    "dma_wait_pct": 72 if streaming else 0,
                    "output_active": streaming,
                },
            }
        return body

    def identity(self, macs=True) -> dict:
        ident = deepcopy(self.state["identity"])
        if macs:
            ident["mac"] = {
                "sta": {"current": "24:6f:28:11:22:33", "factory": "24:6f:28:11:22:33", "overridden": False},
                "ap": {"current": "24:6f:28:11:22:34", "factory": "24:6f:28:11:22:34", "overridden": False},
            }
            if self.state.get("supports_bt"):
                ident["mac"]["bt"] = {
                    "current": "24:6f:28:11:22:35",
                    "factory": "24:6f:28:11:22:35",
                    "overridden": False,
                }
        return ident

    def volume_get(self) -> dict:
        vol = deepcopy(self.state["volume"])
        vol["volume"] = max(int(vol.get("l", 0)), int(vol.get("r", 0)))
        return vol

    def system_tasks(self) -> dict:
        tasks = [
            {"name": "IDLE0", "prio": 0, "stack_hwm": 1024, "runtime": 120000, "runtime_pct": 62.0, "core": 0},
            {"name": "IDLE1", "prio": 0, "stack_hwm": 980, "runtime": 88000, "runtime_pct": 45.0, "core": 1},
            {"name": "httpd", "prio": 10, "stack_hwm": 2048, "runtime": 4200, "runtime_pct": 2.1, "core": 0},
            {"name": "usb_pump", "prio": 16, "stack_hwm": 1536, "runtime": 9100, "runtime_pct": 4.6, "core": 1},
            {"name": "audio", "prio": 18, "stack_hwm": 1800, "runtime": 14000, "runtime_pct": 7.2, "core": 1},
        ]
        return {"count": len(tasks), "tasks": tasks}

    def system_identity(self) -> dict:
        return {
            "chip": {"model": "ESP32-S3", "revision": 2, "cores": 2},
            "firmware": {
                "version": "mock-0.4.0",
                "project": "amped-esp32s3-n16r8-idf",
                "build_date": "Dec 24 2026",
                "build_time": "13:58:00",
                "idf_ver": "v5.3.2",
                "elf_sha256": "a1b2c3d4e5f60718293a4b5c6d7e8f90112233445566778899aabbccddeeff00",
            },
            "net": {
                "sta_mac": "24:6f:28:11:22:33",
                "ap_mac": "24:6f:28:11:22:34",
                "bt_mac": "24:6f:28:11:22:35",
                "hostname": self.state["identity"]["hostname"],
            },
            "identity": self.identity(True),
            "free_heap": 148320,
            "free_psram": 6291456,
            "wifi": self.metrics(False)["wifi"],
        }

    def wifi_state(self) -> dict:
        ident = self.state["identity"]
        snap = self.state["snapcast"]
        return {
            "ap_only": False,
            "ap_running": False,
            "sta_connected": True,
            "ssid": "home-5g",
            "rssi": -58,
            "channel": 36,
            "ip": "10.0.80.41",
            "ap_ssid": "",
            "ap_ip": "0.0.0.0",
            "state": "idle",
            "supports_usb": True,
            "device_name": self.state["device_name"],
            "hostname": ident["hostname"],
            "hostname_custom": ident["hostname_custom"],
            "snapcast_host": snap["host"],
            "snapcast_port": snap["port"],
            "usb_auto_switch": self.state["usb_auto_switch"],
        }


DEVICE = MockDevice()


def json_body(handler: BaseHTTPRequestHandler) -> dict:
    length = int(handler.headers.get("Content-Length") or 0)
    raw = handler.rfile.read(length) if length else b"{}"
    if not raw:
        return {}
    ctype = handler.headers.get("Content-Type", "")
    if "application/x-www-form-urlencoded" in ctype:
        parsed = parse_qs(raw.decode("utf-8"), keep_blank_values=True)
        return {k: v[0] if v else "" for k, v in parsed.items()}
    try:
        data = json.loads(raw.decode("utf-8"))
        return data if isinstance(data, dict) else {}
    except json.JSONDecodeError:
        return {}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        print(f"[mock] {self.address_string()} {fmt % args}", flush=True)

    def send_json(self, payload, status=200) -> None:
        raw = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def send_bytes(self, data: bytes, content_type: str, status=200) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/api/state":
            self.send_json(DEVICE.snapshot())
            return
        if path == "/api/state/stream":
            self.stream_state()
            return
        if path == "/api/logs/stream":
            self.stream_logs()
            return
        if path == "/api/system":
            body = DEVICE.metrics(True)
            body.update(DEVICE.system_identity())
            self.send_json(body)
            return
        if path == "/api/system/metrics":
            self.send_json(DEVICE.metrics(True))
            return
        if path == "/api/system/summary":
            self.send_json(DEVICE.metrics(False))
            return
        if path == "/api/system/identity":
            self.send_json(DEVICE.system_identity())
            return
        if path == "/api/system/tasks":
            self.send_json(DEVICE.system_tasks())
            return
        if path == "/api/identity":
            self.send_json(DEVICE.identity(True))
            return
        if path == "/api/volume":
            qs = parse_qs(urlparse(self.path).query)
            if "v" in qs and qs["v"]:
                try:
                    v = int(qs["v"][0])
                except ValueError:
                    v = DEVICE.state["volume"]["l"]
                v = max(0, min(100, v))
                with DEVICE.lock:
                    DEVICE.state["volume"]["l"] = DEVICE.state["volume"]["r"] = v
                    DEVICE.bump()
            self.send_json(DEVICE.volume_get())
            return
        if path == "/api/bluetooth":
            self.send_json({"pin": DEVICE.pin, **DEVICE.snapshot()["bluetooth"]})
            return
        if path == "/api/wifi/state":
            self.send_json(DEVICE.wifi_state())
            return
        if path == "/api/wifi/scan":
            self.send_json({
                "networks": [
                    {"ssid": "home-5g", "rssi": -52, "channel": 36, "auth": 4},
                    {"ssid": "home-iot", "rssi": -67, "channel": 1, "auth": 3},
                    {"ssid": "neighbor", "rssi": -78, "channel": 6, "auth": 3},
                ]
            })
            return
        if path == "/api/eq/presets":
            self.send_json({
                "active": DEVICE.state["eq"]["active_slot"] if DEVICE.state["eq"]["active_slot"] != 255 else None,
                "slots": [
                    {"index": p["index"], "name": p["name"], "saved": p["saved"]}
                    for p in DEVICE.presets
                ],
                "factory": [{"name": n} for n in ("Flat", "Bass Boost", "Vocals", "Treble Clarity")],
            })
            return
        if path == "/api/test-tone":
            self.send_json(DEVICE.snapshot()["test_tone"])
            return
        if path == "/api/status":
            st = DEVICE.snapshot()
            self.send_json({"source": 4, "volume": st["volume"]["l"], "snap_host": st["snapcast"]["host"], "snap_port": st["snapcast"]["port"]})
            return
        if path == "/setup":
            self.send_bytes(load_setup_html(), "text/html; charset=utf-8")
            return
        if path in ("/openapi.yaml", "/docs", "/docs/", "/COPYING"):
            mapped = {
                "/openapi.yaml": "/api/openapi.yaml",
                "/docs": "/docs/index.html",
                "/docs/": "/docs/index.html",
                "/COPYING": "/COPYING.txt",
            }[path]
            self.serve_static(mapped)
            return
        self.serve_static(path)

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        body = json_body(self)
        with DEVICE.lock:
            if path == "/api/volume":
                if "l" in body:
                    DEVICE.state["volume"]["l"] = int(body["l"])
                if "r" in body:
                    DEVICE.state["volume"]["r"] = int(body["r"])
                if "v" in body:
                    DEVICE.state["volume"]["l"] = DEVICE.state["volume"]["r"] = int(body["v"])
                if "muted" in body:
                    DEVICE.state["volume"]["muted"] = bool(body["muted"])
                DEVICE.bump()
                vol = DEVICE.state["volume"]
                self.send_json({"l": vol["l"], "r": vol["r"], "muted": vol["muted"]})
                return
            if path == "/api/volume/protocol":
                proto_name = body.get("protocol")
                slot = DEVICE.state["volume"]["protocols"].get(proto_name)
                if not slot:
                    self.send_json({"error": "unknown protocol"}, 400)
                    return
                if "volume" in body:
                    slot["v"] = int(body["volume"])
                if "muted" in body:
                    slot["muted"] = bool(body["muted"])
                DEVICE.bump()
                self.send_json({"protocol": proto_name, "v": slot["v"], "muted": slot["muted"]})
                return
            if path == "/api/volume/settings":
                vol = DEVICE.state["volume"]
                for key in ("mode", "enc_double_click_ms", "enc_hold_ms", "enc_step_master"):
                    if key in body:
                        vol[key] = body[key]
                if "arb_grace_ms" in body:
                    DEVICE.state["arb_grace_ms"] = int(body["arb_grace_ms"])
                if "enc_tap_actions" in body:
                    vol["enc_tap_actions"].update(body["enc_tap_actions"])
                if "enc_step" in body:
                    for name, step in body["enc_step"].items():
                        if name in vol["protocols"]:
                            vol["protocols"][name]["enc_step"] = int(step)
                if "zero_is_mute" in body:
                    for name, flag in body["zero_is_mute"].items():
                        if name in vol["protocols"]:
                            vol["protocols"][name]["zero_is_mute"] = bool(flag)
                if "initial" in body:
                    for name, init in body["initial"].items():
                        if name in vol["protocols"]:
                            vol["protocols"][name]["init"] = int(init)
                for field, proto_name in (
                    ("snap_idle_s", "snapclient"),
                    ("airplay_idle_s", "airplay"),
                    ("spotify_idle_s", "spotify"),
                ):
                    if field in body:
                        vol["protocols"][proto_name]["idle_disconnect_s"] = int(body[field])
                self.send_json(DEVICE.bump())
                return
            if path == "/api/channels":
                DEVICE.state["channels"].update({k: body[k] for k in body if k in ("stereo_mono", "l_on", "r_on")})
                self.send_json(DEVICE.bump()["channels"])
                return
            if path == "/api/mode":
                mode = body.get("mode") or "usb"
                DEVICE.state["mode"] = mode
                DEVICE.state["active_owner"] = mode
                DEVICE.state["volume"]["active_protocol"] = "usb" if mode == "usb" else mode
                DEVICE.state["usb"]["streaming"] = mode == "usb"
                self.send_json({"mode": mode, "reboot": False})
                DEVICE.bump()
                return
            if path == "/api/snapcast":
                DEVICE.state["snapcast"]["host"] = body.get("host", DEVICE.state["snapcast"]["host"])
                DEVICE.state["snapcast"]["port"] = int(body.get("port", DEVICE.state["snapcast"]["port"]))
                self.send_json(DEVICE.bump()["snapcast"])
                return
            if path == "/api/dlna":
                DEVICE.state["dlna"].update({k: body[k] for k in body if k in ("enabled", "name")})
                self.send_json(DEVICE.bump()["dlna"])
                return
            if path == "/api/autoswitch":
                reboot = False
                if "enabled" in body:
                    DEVICE.state["auto_switch"] = bool(body["enabled"])
                if "usb_auto_switch" in body:
                    prev = DEVICE.state["usb_auto_switch"]
                    DEVICE.state["usb_auto_switch"] = bool(body["usb_auto_switch"])
                    if DEVICE.state["mode"] == "usb" and prev != DEVICE.state["usb_auto_switch"]:
                        reboot = False  # mock applies immediately
                if "mixer" in body and isinstance(body["mixer"], dict):
                    DEVICE.state["mixer"].update(body["mixer"])
                DEVICE.bump()
                self.send_json({
                    "enabled": DEVICE.state["auto_switch"],
                    "usb_auto_switch": DEVICE.state["usb_auto_switch"],
                    "mixer": DEVICE.state["mixer"],
                    "reboot": reboot,
                    "active_owner": DEVICE.state.get("active_owner") or DEVICE.state["mode"],
                })
                return
            if path == "/api/voice-feedback":
                DEVICE.state["voice_feedback"] = bool(body.get("enabled"))
                self.send_json({"enabled": DEVICE.state["voice_feedback"]})
                DEVICE.bump()
                return
            if path == "/api/audio-stats-log":
                DEVICE.state["audio_stats_log"] = bool(body.get("enabled"))
                self.send_json({"enabled": DEVICE.state["audio_stats_log"]})
                DEVICE.bump()
                return
            if path == "/api/uart-logs":
                DEVICE.state["uart_logs"] = bool(body.get("enabled"))
                self.send_json({"enabled": DEVICE.state["uart_logs"]})
                DEVICE.bump()
                return
            if path == "/api/knob-logs":
                DEVICE.state["knob_logs"] = bool(body.get("enabled"))
                self.send_json({"enabled": DEVICE.state["knob_logs"]})
                DEVICE.bump()
                return
            if path == "/api/device-name":
                name = str(body.get("name") or DEVICE.state["device_name"])[:31]
                DEVICE.state["device_name"] = name
                DEVICE.state["identity"]["device_name"] = name
                DEVICE.state["identity"]["mdns"]["instance"] = name
                DEVICE.state["dlna"]["name"] = name
                self.send_json({"name": name})
                DEVICE.bump()
                return
            if path == "/api/identity":
                ident = DEVICE.state["identity"]
                if "name" in body:
                    DEVICE.state["device_name"] = str(body["name"])[:31]
                    ident["device_name"] = DEVICE.state["device_name"]
                if "hostname" in body:
                    ident["hostname"] = str(body["hostname"])
                    ident["hostname_custom"] = True
                    ident["mdns"]["hostname"] = ident["hostname"]
                    ident["mdns"]["url"] = f"http://{ident['hostname']}.local/"
                self.send_json({**DEVICE.identity(True), "reboot": False})
                DEVICE.bump()
                return
            if path == "/api/bluetooth":
                if "pin" in body:
                    DEVICE.pin = str(body["pin"])
                if body.get("discoverable"):
                    DEVICE.state["bluetooth"] = {"connected": False, "discoverable": True, "window_ms_left": 180000}
                self.send_json({"pin": DEVICE.pin, **DEVICE.state["bluetooth"]})
                DEVICE.bump()
                return
            if path == "/api/led":
                led = DEVICE.state["led"]
                mapping = {
                    "mode": "color_mode",
                    "color_mode": "color_mode",
                    "pattern": "pattern",
                    "color": "color",
                    "brightness": "brightness",
                }
                for src, dst in mapping.items():
                    if src in body:
                        led[dst] = body[src]
                if body.get("reset_protocol_colors"):
                    led["protocol_colors"] = deepcopy(DEFAULT_LED_PROTO_COLORS)
                if "protocol_colors" in body and isinstance(body["protocol_colors"], dict):
                    led["protocol_colors"].update(body["protocol_colors"])
                DEVICE.bump()
                self.send_json(deepcopy(led))
                return
            if path == "/api/eq":
                eq = DEVICE.state["eq"]
                if "enabled" in body:
                    eq["enabled"] = bool(body["enabled"])
                if "band_count" in body:
                    eq["band_count"] = int(body["band_count"])
                if "bands" in body:
                    eq["bands"] = body["bands"]
                if "channel_mode" in body:
                    eq["channel_mode"] = body["channel_mode"]
                self.send_json(DEVICE.bump()["eq"])
                return
            if path == "/api/eq/headroom":
                hr = DEVICE.state["eq"]["headroom"]
                if "mode" in body:
                    hr["mode"] = body["mode"]
                if "manual_db" in body:
                    hr["manual_db"] = body["manual_db"]
                self.send_json(DEVICE.bump()["eq"]["headroom"])
                return
            if path == "/api/test-tone":
                DEVICE.state["test_tone"].update(body)
                self.send_json(DEVICE.bump()["test_tone"])
                return
            if path == "/api/wifi/power-save":
                DEVICE.state["wifi"]["power_save"] = body.get("mode", "none")
                self.send_json({"mode": DEVICE.state["wifi"]["power_save"], "applies_on_next_boot": True})
                DEVICE.bump()
                return
            if path == "/api/wifi/auto-reconnect":
                DEVICE.state["wifi"]["ap_auto_reconnect"] = bool(body.get("enabled"))
                self.send_json({"enabled": DEVICE.state["wifi"]["ap_auto_reconnect"]})
                DEVICE.bump()
                return
            if path == "/api/wifi/validate":
                ssid = body.get("ssid") or ""
                password = body.get("pass") or ""
                if not ssid:
                    DEVICE.last_wifi_validate = None
                    self.send_json({"ok": False, "reason": "NO_AP_FOUND", "detail": "empty ssid"})
                    return
                if password == "" and ssid == "home-5g":
                    password = "saved-pass"
                if password == "wrong":
                    DEVICE.last_wifi_validate = None
                    self.send_json({"ok": False, "reason": "AUTH_FAIL", "detail": "mock password rejected"})
                    return
                DEVICE.last_wifi_validate = {"ssid": ssid, "pass": password, "ip": "10.0.80.41"}
                self.send_json({"ok": True, "reason": "OK", "ip": "10.0.80.41"})
                return
            if path == "/api/wifi/commit":
                if not DEVICE.last_wifi_validate:
                    self.send_json({"error": "no successful validate in this session"}, 400)
                    return
                if "device_name" in body and body["device_name"]:
                    name = str(body["device_name"])[:31]
                    DEVICE.state["device_name"] = name
                    DEVICE.state["identity"]["device_name"] = name
                    DEVICE.state["identity"]["mdns"]["instance"] = name
                    DEVICE.state["dlna"]["name"] = name
                if "hostname" in body:
                    host = body["hostname"]
                    if host:
                        DEVICE.state["identity"]["hostname"] = str(host)
                        DEVICE.state["identity"]["hostname_custom"] = True
                        DEVICE.state["identity"]["mdns"]["hostname"] = str(host)
                        DEVICE.state["identity"]["mdns"]["url"] = f"http://{host}.local/"
                if "snapcast_host" in body and body["snapcast_host"]:
                    host = str(body["snapcast_host"]).strip()
                    port = DEVICE.state["snapcast"]["port"]
                    if ":" in host:
                        maybe_host, maybe_port = host.rsplit(":", 1)
                        if maybe_port.isdigit():
                            host, port = maybe_host, int(maybe_port)
                    DEVICE.state["snapcast"]["host"] = host
                    DEVICE.state["snapcast"]["port"] = port
                if "snapcast_port" in body:
                    DEVICE.state["snapcast"]["port"] = int(body["snapcast_port"])
                if "usb_auto_switch" in body:
                    DEVICE.state["usb_auto_switch"] = bool(body["usb_auto_switch"])
                    if DEVICE.state["usb_auto_switch"]:
                        DEVICE.state["mode"] = "usb"
                hostname = DEVICE.state["identity"]["hostname"]
                ip = DEVICE.last_wifi_validate["ip"]
                DEVICE.bump()
                self.send_json({
                    "ok": True,
                    "reboot": True,
                    "hostname": hostname,
                    "redirect_url": f"http://{hostname}.local/",
                    "ip": ip,
                    "ip_url": f"http://{ip}/",
                })
                return
            if path == "/api/wifi":
                self.send_json({"ok": True})
                return
            if path == "/api/reset":
                scope = body.get("scope") or "audio"
                if scope in ("eq",):
                    DEVICE.state["eq"]["bands"] = deepcopy(DEFAULT_BANDS)
                    DEVICE.state["eq"]["enabled"] = False
                self.send_json({"scope": scope, "reboot": scope in ("wifi", "bluetooth", "all", "factory")})
                DEVICE.bump()
                return
            if path.startswith("/api/eq/presets/"):
                self.handle_preset_post(path, body)
                return
        self.send_json({"error": "not found"}, 404)

    def do_DELETE(self) -> None:
        path = urlparse(self.path).path
        if path.startswith("/api/eq/presets/"):
            try:
                idx = int(path.rsplit("/", 1)[-1])
            except ValueError:
                self.send_json({"error": "bad index"}, 400)
                return
            if 0 <= idx < 10:
                DEVICE.presets[idx] = {"index": idx, "name": f"Preset {idx + 1}", "saved": False}
                if DEVICE.state["eq"]["active_slot"] == idx:
                    DEVICE.state["eq"]["active_slot"] = 255
                self.send_json({"index": idx, "deleted": True})
                DEVICE.bump()
                return
        self.send_json({"error": "not found"}, 404)

    def handle_preset_post(self, path: str, body: dict) -> None:
        parts = path.strip("/").split("/")
        # api eq presets idx action
        if len(parts) < 5:
            self.send_json({"error": "bad preset path"}, 400)
            return
        try:
            idx = int(parts[3])
        except ValueError:
            self.send_json({"error": "bad index"}, 400)
            return
        action = parts[4]
        if not (0 <= idx < 10):
            self.send_json({"error": "bad index"}, 400)
            return
        if action == "save":
            name = str(body.get("name") or f"Preset {idx + 1}")[:32]
            DEVICE.presets[idx] = {
                "index": idx,
                "name": name,
                "saved": True,
                "bands": deepcopy(DEVICE.state["eq"]["bands"]),
                "band_count": DEVICE.state["eq"]["band_count"],
                "channel_mode": DEVICE.state["eq"]["channel_mode"],
            }
            DEVICE.state["eq"]["active_slot"] = idx
            DEVICE.bump()
            self.send_json({"index": idx, "name": name, "saved": True})
            return
        elif action == "load":
            slot = DEVICE.presets[idx]
            if not slot.get("saved") or "bands" not in slot:
                self.send_json({"error": "slot empty"}, 404)
                return
            DEVICE.state["eq"]["bands"] = deepcopy(slot["bands"])
            DEVICE.state["eq"]["band_count"] = int(slot.get("band_count") or len(slot["bands"]))
            DEVICE.state["eq"]["channel_mode"] = slot.get("channel_mode") or "ganged"
            DEVICE.state["eq"]["active_slot"] = idx
            DEVICE.state["eq"]["enabled"] = True
            DEVICE.bump()
            self.send_json({"index": idx, "name": slot["name"], "eq": deepcopy(DEVICE.state["eq"])})
            return
        elif action == "rename":
            if not DEVICE.presets[idx].get("saved"):
                self.send_json({"error": "slot empty"}, 404)
                return
            DEVICE.presets[idx]["name"] = str(body.get("name") or DEVICE.presets[idx]["name"])[:32]
            DEVICE.bump()
            self.send_json({"index": idx, "name": DEVICE.presets[idx]["name"]})
            return
        else:
            self.send_json({"error": "unknown action"}, 400)
            return

    def stream_state(self) -> None:
        queue: list = []
        with DEVICE.lock:
            DEVICE.state_subs.append(queue)
            first = deepcopy(DEVICE.state)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        try:
            self.wfile.write(f"event: snapshot\nid: {first['_v']}\ndata: {json.dumps(first)}\n\n".encode("utf-8"))
            self.wfile.flush()
            last_ping = time.time()
            while True:
                if queue:
                    snap = queue.pop(0)
                    self.wfile.write(f"event: snapshot\nid: {snap['_v']}\ndata: {json.dumps(snap)}\n\n".encode("utf-8"))
                    self.wfile.flush()
                elif time.time() - last_ping > 10:
                    self.wfile.write(b"event: ping\ndata: 0\n\n")
                    self.wfile.flush()
                    last_ping = time.time()
                else:
                    time.sleep(0.2)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        finally:
            with DEVICE.lock:
                if queue in DEVICE.state_subs:
                    DEVICE.state_subs.remove(queue)

    def stream_logs(self) -> None:
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        try:
            for entry in DEVICE.logs:
                self.wfile.write(f"data: {json.dumps(entry)}\n\n".encode("utf-8"))
            self.wfile.flush()
            n = 0
            while True:
                time.sleep(2.0)
                n += 1
                t = int((time.time() - STARTED) * 1000)
                entry = {"t": t, "line": f"I ({t}) mock: heartbeat {n} heap={148320 - n}"}
                DEVICE.logs.append(entry)
                self.wfile.write(f"data: {json.dumps(entry)}\n\n".encode("utf-8"))
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass

    def serve_static(self, path: str) -> None:
        rel = path.lstrip("/") or "index.html"
        candidate = (WEB / rel).resolve()
        if not str(candidate).startswith(str(WEB.resolve())):
            self.send_json({"error": "forbidden"}, 403)
            return
        if candidate.is_dir():
            candidate = candidate / "index.html"
        if path.startswith("/api/"):
            self.send_json({"error": "not found"}, 404)
            return
        if not candidate.is_file():
            # SPA fallback for client routes such as /mode, /audio, /dsp.
            # Firmware refuses this fallback for /api/* so a missing handler
            # 404s instead of returning index.html.
            if "." not in Path(rel).name:
                candidate = WEB / "index.html"
            else:
                self.send_bytes(b"not found", "text/plain", 404)
                return
        data = candidate.read_bytes()
        ctype = mimetypes.guess_type(str(candidate))[0] or "application/octet-stream"
        if candidate.suffix == ".js" or candidate.suffix == ".mjs":
            ctype = "text/javascript"
        elif candidate.suffix == ".css":
            ctype = "text/css"
        elif candidate.suffix == ".html":
            ctype = "text/html; charset=utf-8"
        elif candidate.suffix == ".svg":
            ctype = "image/svg+xml"
        elif candidate.suffix in (".yaml", ".yml"):
            ctype = "text/yaml"
        self.send_bytes(data, ctype)


def main() -> None:
    parser = argparse.ArgumentParser(description="Mock Pareto Amp device for standalone Web UI testing")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--airplay-version", type=int, choices=(1, 2), default=2)
    args = parser.parse_args()
    DEVICE.state["airplay_version"] = args.airplay_version
    httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"Mock Pareto Amp UI: http://{args.host}:{args.port}", flush=True)
    print(
        f"S3 profile: USB + AirPlay {args.airplay_version} + Spotify, no Bluetooth. Ctrl+C to stop.",
        flush=True,
    )
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nstopped")
        httpd.server_close()


if __name__ == "__main__":
    main()
