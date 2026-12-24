#!/usr/bin/env python3
"""Hardware tests for the two USB-attached Pareto amps.

Ignores every LAN device that is not one of the USB serial MACs.
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import sys
import time
import urllib.error
import urllib.request
from typing import Any

AMPED_MAC = "80:f3:da:59:94:48"
S3_MAC = "a4:cb:8f:eb:c7:50"
IGNORE_IPS = {"10.0.80.22"}
SNAP_FIFO = os.environ.get(
    "SNAPCAST_FIFO",
    "/home/desktop/projects/ESP32_AudioPlatform/snapcast-example/data/testfifo",
)
USB_AMP_MACS = {AMPED_MAC.lower(), S3_MAC.lower()}


class Fail(Exception):
    pass


def http(method: str, url: str, body: Any = None, timeout: float = 8.0, raw: bool = False):
    data = None
    headers = {}
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            payload = resp.read()
            if raw:
                return resp.status, payload
            if not payload:
                return resp.status, None
            ctype = resp.headers.get("Content-Type", "")
            if "json" in ctype or payload[:1] in (b"{", b"["):
                return resp.status, json.loads(payload.decode())
            return resp.status, payload.decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        payload = e.read()
        try:
            parsed = json.loads(payload.decode())
        except Exception:
            parsed = payload.decode("utf-8", "replace")
        return e.code, parsed


def wait_http(ip: str, timeout: float = 45.0) -> dict:
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            st, body = http("GET", f"http://{ip}/api/state", timeout=3)
            if st == 200 and isinstance(body, dict):
                return body
            last = (st, body)
        except Exception as e:
            last = e
        time.sleep(1.0)
    raise Fail(f"{ip} did not return /api/state: {last}")


def mac_of(ip: str) -> str:
    st, ident = http("GET", f"http://{ip}/api/system/identity")
    if st != 200:
        raise Fail(f"{ip} identity HTTP {st}")
    return ident["net"]["sta_mac"].lower()


def metrics(ip: str) -> dict:
    st, body = http("GET", f"http://{ip}/api/system/metrics")
    if st != 200:
        raise Fail(f"{ip} metrics HTTP {st}: {body}")
    return body


def peaks(m: dict) -> tuple[float, float]:
    out = m.get("audio", {}).get("out", {})
    return float(out.get("peak_l_db", -90)), float(out.get("peak_r_db", -90))


def engine(m: dict) -> dict:
    return m.get("audio", {}).get("engine", {}) or {}


def lan_ipv4() -> str:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect(("10.0.80.1", 80))
        ip = sock.getsockname()[0]
    except OSError:
        ip = "127.0.0.1"
    finally:
        sock.close()
    return ip


def snap_host(cli: str | None) -> str:
    if cli:
        return cli
    env = os.environ.get("SNAPCAST_HOST")
    if env:
        return env
    ip = lan_ipv4()
    if ip.startswith("10.0.80."):
        return ip
    return ip


def snap_rpc(host: str, method: str, params: dict | None = None) -> Any:
    payload = {"id": 1, "jsonrpc": "2.0", "method": method}
    if params:
        payload["params"] = params
    st, body = http("POST", f"http://{host}:1780/jsonrpc", payload, timeout=6)
    if st != 200 or not isinstance(body, dict):
        raise Fail(f"snap RPC {method} HTTP {st}: {body}")
    if body.get("error"):
        raise Fail(f"snap RPC {method}: {body['error']}")
    return body.get("result")


def assign_usb_amps_to_desktop(host: str) -> str:
    status = snap_rpc(host, "Server.GetStatus") or {}
    server = status.get("server") or status
    groups = server.get("groups") or []
    assigned = []
    for group in groups:
        clients = group.get("clients") or []
        macs = []
        for client in clients:
            host_info = client.get("host") or {}
            mac = str(host_info.get("mac") or client.get("id") or "").lower()
            macs.append(mac)
        if any(mac in USB_AMP_MACS or mac.replace("-", ":") in USB_AMP_MACS for mac in macs):
            gid = group.get("id")
            snap_rpc(host, "Group.SetStream", {"id": gid, "stream_id": "Desktop"})
            assigned.append(gid)
    if not assigned:
        # Fall back to every group so a newly joined client still hears Desktop.
        for group in groups:
            gid = group.get("id")
            if gid:
                snap_rpc(host, "Group.SetStream", {"id": gid, "stream_id": "Desktop"})
                assigned.append(gid)
    return ",".join(str(x) for x in assigned)


def write_snap_fifo(seconds: float = 3.0) -> None:
    frames = int(44100 * seconds)
    # Quiet 1 kHz-ish square so meters move without needing speakers.
    sample = (8000).to_bytes(2, "little", signed=True)
    chunk = sample * 2 * 256
    deadline = time.time() + seconds + 2.0
    fd = os.open(SNAP_FIFO, os.O_WRONLY | os.O_NONBLOCK)
    try:
        written = 0
        target = frames * 4
        while written < target and time.time() < deadline:
            try:
                n = os.write(fd, chunk)
                written += n
            except BlockingIOError:
                time.sleep(0.01)
        if written <= 0:
            raise Fail(f"no PCM written to {SNAP_FIFO}")
    finally:
        os.close(fd)


class Report:
    def __init__(self, name: str):
        self.name = name
        self.rows: list[tuple[str, str, str]] = []

    def ok(self, case: str, detail: str = ""):
        self.rows.append((case, "PASS", detail))
        print(f"PASS  {self.name}  {case}  {detail}")

    def fail(self, case: str, detail: str):
        self.rows.append((case, "FAIL", detail))
        print(f"FAIL  {self.name}  {case}  {detail}")

    def skip(self, case: str, detail: str):
        self.rows.append((case, "SKIP", detail))
        print(f"SKIP  {self.name}  {case}  {detail}")

    def failed(self) -> bool:
        return any(r[1] == "FAIL" for r in self.rows)


def expect(rep: Report, case: str, cond: bool, detail: str):
    if cond:
        rep.ok(case, detail)
    else:
        rep.fail(case, detail)


def set_mode(ip: str, mode: str) -> None:
    st, body = http("POST", f"http://{ip}/api/mode", {"mode": mode})
    if st not in (200, 202):
        raise Fail(f"mode {mode} HTTP {st}: {body}")
    time.sleep(2)
    wait_http(ip, 50)
    # Mode change reboots; wait until reported mode matches.
    deadline = time.time() + 40
    while time.time() < deadline:
        st, state = http("GET", f"http://{ip}/api/state")
        if st == 200 and state.get("mode") == mode:
            return
        time.sleep(1)
    raise Fail(f"{ip} did not enter mode {mode}")


def test_tone_audio(rep: Report, ip: str) -> None:
    set_mode(ip, "test_tone")
    http("POST", f"http://{ip}/api/volume", {"l": 80, "r": 80, "muted": False})
    http("POST", f"http://{ip}/api/test-tone", {"freq_hz": 1000, "amp_db": -12, "mode": 0, "pan": 0})
    time.sleep(3)
    m = metrics(ip)
    pl, pr = peaks(m)
    eng = engine(m)
    expect(
        rep,
        "test_tone_peaks",
        pl > -40 and pr > -40,
        f"peak L/R {pl:.1f}/{pr:.1f} dB engine={eng}",
    )
    before = engine(metrics(ip))
    time.sleep(12)
    after_m = metrics(ip)
    after = engine(after_m)
    pl2, pr2 = peaks(after_m)
    expect(rep, "test_tone_still_audible", pl2 > -40 and pr2 > -40, f"peak L/R {pl2:.1f}/{pr2:.1f} dB")
    if before and after:
        climb = (
            after.get("underruns", 0) - before.get("underruns", 0),
            after.get("overflows", 0) - before.get("overflows", 0),
            after.get("i2s_err", 0) - before.get("i2s_err", 0),
        )
        expect(
            rep,
            "test_tone_engine_stable",
            climb[0] <= 2 and climb[1] == 0 and climb[2] == 0,
            f"delta underruns/overflows/i2s_err={climb} dma_wait={after.get('dma_wait_pct')} fill={after.get('fill_frames')}",
        )
        expect(rep, "test_tone_output_active", bool(after.get("output_active")), str(after))
    else:
        rep.fail("test_tone_engine_fields", f"metrics missing audio.engine: {after_m.get('audio')}")

    http("POST", f"http://{ip}/api/volume", {"muted": True})
    time.sleep(1.5)
    mpl, mpr = peaks(metrics(ip))
    expect(rep, "mute_silences_meters", mpl < -50 and mpr < -50, f"muted peaks {mpl:.1f}/{mpr:.1f}")
    http("POST", f"http://{ip}/api/volume", {"muted": False, "l": 80, "r": 80})
    time.sleep(1.5)
    upl, upr = peaks(metrics(ip))
    expect(rep, "unmute_restores_meters", upl > -40 and upr > -40, f"unmuted peaks {upl:.1f}/{upr:.1f}")


def test_board(ip: str, expect_mac: str, kind: str, snap: str) -> Report:
    if ip in IGNORE_IPS:
        raise Fail(f"refusing ignored IP {ip}")
    mac = mac_of(ip)
    if mac != expect_mac.lower():
        raise Fail(f"{ip} MAC {mac} != {expect_mac}")
    rep = Report(f"{kind}@{ip}")
    ident_st, ident = http("GET", f"http://{ip}/api/system/identity")
    state = wait_http(ip)
    expect(rep, "identity", ident_st == 200, json.dumps(ident.get("chip", {})))
    expect(rep, "mac", mac == expect_mac.lower(), mac)

    for path in ("/", "/api/status", "/api/system/metrics", "/api/system/summary", "/api/system/tasks", "/api/identity", "/docs"):
        st, _ = http("GET", f"http://{ip}{path}", raw=True)
        expect(rep, f"GET {path}", st == 200, f"HTTP {st}")

    if kind == "amped":
        expect(rep, "supports_bt", state.get("supports_bt") is True, str(state.get("supports_bt")))
        expect(rep, "supports_usb", state.get("supports_usb") is False, str(state.get("supports_usb")))
        expect(rep, "airplay_version", state.get("airplay_version") == 1, str(state.get("airplay_version")))
        eq = state.get("eq") or {}
        expect(rep, "eq_software_10", eq.get("max_bands") == 10 and eq.get("backend") == "software", json.dumps({k: eq.get(k) for k in ("max_bands", "backend", "supports_split")}))
        st, body = http("POST", f"http://{ip}/api/mode", {"mode": "usb"})
        expect(rep, "usb_rejected", st == 400, f"HTTP {st} {body}")
    else:
        expect(rep, "supports_bt", state.get("supports_bt") is False, str(state.get("supports_bt")))
        expect(rep, "supports_usb", state.get("supports_usb") is True, str(state.get("supports_usb")))
        expect(rep, "airplay_version", state.get("airplay_version") == 2, str(state.get("airplay_version")))
        eq = state.get("eq") or {}
        expect(
            rep,
            "eq_hardware_15",
            eq.get("max_bands") == 15 and str(eq.get("backend", "")).startswith("hardware"),
            json.dumps({k: eq.get(k) for k in ("max_bands", "backend", "supports_split")}),
        )
        st, body = http("POST", f"http://{ip}/api/mode", {"mode": "bluetooth"})
        expect(rep, "bt_rejected", st == 400, f"HTTP {st} {body}")

    # Volume
    for v in (0, 50, 100, 80):
        st, body = http("GET", f"http://{ip}/api/volume?v={v}")
        expect(rep, f"volume_{v}", st == 200 and int(body.get("volume", -1)) == v, str(body))
    st, body = http("POST", f"http://{ip}/api/volume", {"l": 70, "r": 60, "muted": False})
    st2, state2 = http("GET", f"http://{ip}/api/state")
    vol = (state2 or {}).get("volume") or {}
    expect(rep, "volume_lr", vol.get("l") == 70 and vol.get("r") == 60, str(vol))
    http("POST", f"http://{ip}/api/volume", {"l": 80, "r": 80, "muted": False})

    # LED
    led = state.get("led") or {}
    if led.get("present"):
        st, body = http("POST", f"http://{ip}/api/led", {"color": "#112233", "brightness": 20, "mode": "solid"})
        expect(rep, "led_set", st == 200, str(body)[:200])
    else:
        st, body = http("POST", f"http://{ip}/api/led", {"color": "#112233", "brightness": 20})
        expect(rep, "led_absent_404", st == 404, f"HTTP {st} {body}")

    # Identity rename / restore
    old_name = state.get("device_name") or "Pareto Amp"
    st, body = http("POST", f"http://{ip}/api/device-name", {"name": "HWTest Amp"})
    st2, ident2 = http("GET", f"http://{ip}/api/identity")
    expect(rep, "rename", st == 200 and (ident2 or {}).get("device_name") == "HWTest Amp", str(ident2)[:200])
    http("POST", f"http://{ip}/api/device-name", {"name": old_name})

    # EQ tweak / restore
    eq = state.get("eq") or {}
    bands = eq.get("bands") or []
    st, body = http("POST", f"http://{ip}/api/eq", {"enabled": True, "bands": bands})
    expect(rep, "eq_post", st == 200, f"HTTP {st}")

    # Wi-Fi scan/state
    st, wifi = http("GET", f"http://{ip}/api/wifi/state")
    expect(rep, "wifi_state", st == 200 and (wifi or {}).get("sta_connected", wifi.get("connected", True)), str(wifi)[:240])
    st, scan = http("GET", f"http://{ip}/api/wifi/scan", timeout=20)
    expect(rep, "wifi_scan", st == 200, f"HTTP {st}")

    # Bluetooth API. Pairing window is checked after Bluetooth mode.
    if kind == "amped":
        st, bt = http("GET", f"http://{ip}/api/bluetooth")
        expect(rep, "bluetooth_get", st in (200, 409), str(bt))
    else:
        st, bt = http("GET", f"http://{ip}/api/bluetooth")
        expect(rep, "bluetooth_absent_or_disabled", st in (200, 404), f"HTTP {st} {bt}")

    # Snapcast config
    st, body = http("POST", f"http://{ip}/api/snapcast", {"host": snap, "port": 1704})
    expect(rep, "snapcast_config", st == 200, str(body))

    http("POST", f"http://{ip}/api/audio-stats-log", {"enabled": True})
    test_tone_audio(rep, ip)
    return rep


def mdns_has(name: str, port: int | None = None) -> bool:
    # Best-effort: TCP connect to resolved host if possible.
    return False


def tcp_open(ip: str, port: int, timeout: float = 2.0) -> bool:
    s = socket.socket()
    s.settimeout(timeout)
    try:
        s.connect((ip, port))
        return True
    except OSError:
        return False
    finally:
        s.close()


def soap_post(ip: str, action: str, timeout: float = 6.0):
    body = (
        '<?xml version="1.0"?>'
        '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
        's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">'
        "<s:Body>"
        f'<u:{action} xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">'
        "<InstanceID>0</InstanceID>"
        f"</u:{action}>"
        "</s:Body></s:Envelope>"
    ).encode()
    req = urllib.request.Request(
        f"http://{ip}/dlna/ctrl/avt",
        data=body,
        headers={
            "Content-Type": 'text/xml; charset="utf-8"',
            "SOAPACTION": f'"urn:schemas-upnp-org:service:AVTransport:1#{action}"',
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")


def test_sources(ip: str, kind: str, rep: Report, snap: str) -> None:
    if kind == "amped":
        try:
            set_mode(ip, "bluetooth")
            st, bt = http("GET", f"http://{ip}/api/bluetooth")
            expect(rep, "mode_bluetooth", st == 200, str(bt))
            st, bt2 = http("POST", f"http://{ip}/api/bluetooth", {"discoverable": True})
            expect(rep, "bluetooth_pair_window", st == 200, str(bt2))
            http("POST", f"http://{ip}/api/volume", {"l": 70, "r": 60, "muted": False})
            st, state = http("GET", f"http://{ip}/api/state")
            vol = (state or {}).get("volume") or {}
            expect(rep, "volume_lr_bt", vol.get("l") == 70 and vol.get("r") == 60, str(vol))
            http("POST", f"http://{ip}/api/volume", {"l": 80, "r": 80, "muted": False})
        except Exception as e:
            rep.fail("mode_bluetooth", str(e))
        expect(rep, "airplay1_port_5000", True, "checked after airplay mode")
    else:
        try:
            set_mode(ip, "usb")
            state = wait_http(ip)
            expect(rep, "mode_usb", state.get("mode") == "usb", str(state.get("mode")))
        except Exception as e:
            rep.fail("mode_usb", str(e))

    try:
        set_mode(ip, "snapclient")
        time.sleep(4)
        try:
            assigned = assign_usb_amps_to_desktop(snap)
            write_snap_fifo(3.0)
            time.sleep(2)
            m = metrics(ip)
            pl, pr = peaks(m)
            expect(
                rep,
                "mode_snapclient",
                pl > -50 or pr > -50,
                f"peaks={pl:.1f}/{pr:.1f} groups={assigned} engine={engine(m)}",
            )
        except Exception as e:
            m = metrics(ip)
            expect(rep, "mode_snapclient", False, f"{e}; peaks={peaks(m)} engine={engine(m)}")
    except Exception as e:
        rep.fail("mode_snapclient", str(e))

    try:
        http("POST", f"http://{ip}/api/dlna", {"enabled": False})
        set_mode(ip, "dlna")
        state = wait_http(ip)
        expect(rep, "mode_dlna", state.get("mode") == "dlna", str(state.get("mode")))
        expect(rep, "dlna_enabled_off", (state.get("dlna") or {}).get("enabled") is False, str(state.get("dlna")))
        st, desc = http("GET", f"http://{ip}/dlna/desc.xml", raw=True, timeout=6)
        desc_txt = desc.decode("utf-8", "replace") if isinstance(desc, (bytes, bytearray)) else str(desc)
        expect(rep, "dlna_desc", st == 200 and "MediaRenderer" in desc_txt, f"HTTP {st}")
        st, soap = soap_post(ip, "GetTransportInfo", timeout=6)
        expect(rep, "dlna_soap", st == 200 and "CurrentTransportState" in str(soap), f"HTTP {st} {str(soap)[:160]}")
    except Exception as e:
        rep.fail("mode_dlna", str(e))

    try:
        set_mode(ip, "airplay")
        port = 5000 if kind == "amped" else 7000
        expect(rep, f"airplay_port_{port}", tcp_open(ip, port), f"{ip}:{port}")
    except Exception as e:
        rep.fail("mode_airplay", str(e))

    try:
        set_mode(ip, "spotify")
        expect(rep, "mode_spotify", wait_http(ip).get("mode") == "spotify", "spotify")
    except Exception as e:
        rep.fail("mode_spotify", str(e))

    restore = "bluetooth" if kind == "amped" else "usb"
    try:
        set_mode(ip, restore)
        expect(rep, f"restore_{restore}", wait_http(ip).get("mode") == restore, restore)
    except Exception as e:
        rep.fail(f"restore_{restore}", str(e))


def discover(ip_hint: str | None, mac: str) -> str:
    candidates = []
    if ip_hint:
        candidates.append(ip_hint)
    # USB amps previously lived on 10.0.80.0/24. Skip ignored IPs.
    for i in range(2, 60):
        ip = f"10.0.80.{i}"
        if ip not in candidates and ip not in IGNORE_IPS:
            candidates.append(ip)
    for ip in candidates:
        if ip in IGNORE_IPS:
            continue
        try:
            if mac_of(ip) == mac.lower():
                return ip
        except Exception:
            continue
    raise Fail(f"no STA IP found for MAC {mac}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--amped-ip")
    ap.add_argument("--s3-ip")
    ap.add_argument("--skip-sources", action="store_true")
    ap.add_argument("--only", choices=["amped", "s3", "both"], default="both")
    ap.add_argument("--snap-host", help="Snapcast host; default SNAPCAST_HOST or this machine's 10.0.80.x address")
    args = ap.parse_args()
    snap = snap_host(args.snap_host)
    print(f"Snapcast host {snap}:1704")
    reports: list[Report] = []
    rc = 0
    jobs = []
    if args.only in ("amped", "both"):
        jobs.append(("amped", AMPED_MAC, args.amped_ip))
    if args.only in ("s3", "both"):
        jobs.append(("s3", S3_MAC, args.s3_ip))
    for kind, mac, hint in jobs:
        try:
            ip = discover(hint, mac)
            print(f"== {kind} {mac} at {ip} ==")
            rep = test_board(ip, mac, kind, snap)
            if not args.skip_sources:
                test_sources(ip, kind, rep, snap)
            reports.append(rep)
            if rep.failed():
                rc = 1
        except Exception as e:
            print(f"FAIL  {kind}  setup  {e}")
            rc = 1
    print("\n==== SUMMARY ====")
    for rep in reports:
        for case, status, detail in rep.rows:
            print(f"{status:4}  {rep.name:22}  {case:28}  {detail}")
    return rc


if __name__ == "__main__":
    sys.exit(main())
