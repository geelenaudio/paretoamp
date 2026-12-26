#!/usr/bin/env python3
"""Validate a pin-out config, write a HAL overlay, and build a factory image."""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from copy import deepcopy
from pathlib import Path

BOARDS = {
    "amped-esp32-idf": {
        "slug": "amped-esp32",
        "chip": "esp32",
        "flash_mb": 8,
        "family": "amped",
        "tas": False,
        "defaults": {
            "board_name": "Amped-ESP32 (WROVER-N8R8)",
            "i2s": {"bck": 26, "ws": 25, "data": 22},
            "amp_en": 13,
            "i2c": None,
            "ws2812": {"enabled": True, "pin": 12, "count": 12, "max_duty": 10},
            "encoder": {"enabled": False, "a": 32, "b": 33, "sw": 14},
            "media_buttons": {"enabled": False, "prev": 16, "pause": 17, "next": 18},
        },
    },
    "amped-esp32-4mb-idf": {
        "slug": "amped-esp32-4mb",
        "chip": "esp32",
        "flash_mb": 4,
        "family": "amped",
        "tas": False,
        "defaults": {
            "board_name": "Amped-ESP32 (WROVER 4 MB)",
            "i2s": {"bck": 26, "ws": 25, "data": 22},
            "amp_en": 13,
            "i2c": None,
            "ws2812": {"enabled": False, "pin": 12, "count": 12, "max_duty": 10},
            "encoder": {"enabled": True, "a": 32, "b": 33, "sw": 14},
            "media_buttons": {"enabled": False, "prev": 16, "pause": 17, "next": 18},
        },
    },
    "louder-esp32-idf": {
        "slug": "louder-esp32",
        "chip": "esp32",
        "flash_mb": 8,
        "family": "louder",
        "tas": True,
        "defaults": {
            "board_name": "Louder-ESP32-Plus (WROVER-N8R8)",
            "i2s": {"bck": 26, "ws": 25, "data": 22},
            "amp_en": 33,
            "i2c": {"sda": 21, "scl": 27},
            "ws2812": {"enabled": True, "pin": 12, "count": 8, "max_duty": 50},
            "encoder": {"enabled": True, "a": 35, "b": 14, "sw": 13},
            "media_buttons": {"enabled": False, "prev": 16, "pause": 17, "next": 18},
        },
    },
    "amped-esp32s3-idf": {
        "slug": "amped-esp32s3",
        "chip": "esp32s3",
        "flash_mb": 8,
        "family": "amped",
        "tas": False,
        "defaults": {
            "board_name": "Amped-ESP32-S3 (WROOM-N8R8)",
            "i2s": {"bck": 5, "ws": 4, "data": 6},
            "amp_en": 7,
            "i2c": None,
            "ws2812": {"enabled": True, "pin": 9, "count": 1, "max_duty": 50},
            "encoder": {"enabled": False, "a": 12, "b": 13, "sw": 14},
            "media_buttons": {"enabled": False, "prev": 16, "pause": 17, "next": 18},
        },
    },
    "amped-esp32s3-n16r8-idf": {
        "slug": "amped-esp32s3-n16r8",
        "chip": "esp32s3",
        "flash_mb": 16,
        "family": "amped",
        "tas": False,
        "defaults": {
            "board_name": "Amped-ESP32-S3 (N16R8)",
            "i2s": {"bck": 6, "ws": 4, "data": 5},
            "amp_en": 7,
            "i2c": None,
            "ws2812": {"enabled": True, "pin": 48, "count": 1, "max_duty": 50},
            "encoder": {"enabled": True, "a": 12, "b": 13, "sw": 14},
            "media_buttons": {"enabled": True, "prev": 16, "pause": 17, "next": 18},
        },
    },
    "louder-esp32s3-idf": {
        "slug": "louder-esp32s3",
        "chip": "esp32s3",
        "flash_mb": 8,
        "family": "louder",
        "tas": True,
        "defaults": {
            "board_name": "Louder-ESP32-S3 (WROOM-N8R8)",
            "i2s": {"bck": 15, "ws": 16, "data": 7},
            "amp_en": 17,
            "i2c": {"sda": 8, "scl": 9},
            "ws2812": {"enabled": True, "pin": 21, "count": 1, "max_duty": 50},
            "encoder": {"enabled": False, "a": 12, "b": 13, "sw": 14},
            "media_buttons": {"enabled": False, "prev": 10, "pause": 11, "next": 12},
        },
    },
}

ESP32_PINS = {0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33, 34, 35, 36, 37, 38, 39}
ESP32_RESERVED = {
    1: "UART0 TX",
    3: "UART0 RX",
    6: "SPI flash",
    7: "SPI flash",
    8: "SPI flash",
    9: "SPI flash",
    10: "SPI flash",
    11: "SPI flash",
    16: "WROVER PSRAM",
    17: "WROVER PSRAM",
}
ESP32_INPUT_ONLY = {34, 35, 36, 37, 38, 39}
ESP32_STRAPPING = {0, 2, 5, 12, 15}

S3_PINS = set(range(0, 22)) | set(range(35, 49))
S3_RESERVED = {
    19: "USB D-",
    20: "USB D+",
    26: "flash/PSRAM",
    27: "flash/PSRAM",
    28: "flash/PSRAM",
    29: "flash/PSRAM",
    30: "flash/PSRAM",
    31: "flash/PSRAM",
    32: "flash/PSRAM",
    33: "octal PSRAM",
    34: "octal PSRAM",
    35: "octal PSRAM",
    36: "octal PSRAM",
    37: "octal PSRAM",
    43: "UART0 TX",
    44: "UART0 RX",
}
S3_STRAPPING = {0, 3, 45, 46}


def repo_root() -> Path:
    env = os.environ.get("PARETO_ROOT")
    if env:
        return Path(env)
    here = Path(__file__).resolve().parent
    if (here.parent / "pareto-amp").is_dir():
        return here.parent
    if Path("/src/pareto-amp").is_dir():
        return Path("/src")
    return here.parent


def firmware_dir() -> Path:
    return repo_root() / "pareto-amp"


def overlay_path() -> Path:
    return firmware_dir() / "src" / "hal" / "boards" / "custom_overlay.h"


def deep_merge(base: dict, override: dict) -> dict:
    out = deepcopy(base)
    for key, value in override.items():
        if isinstance(value, dict) and isinstance(out.get(key), dict):
            out[key] = deep_merge(out[key], value)
        else:
            out[key] = value
    return out


def load_config(path: Path) -> dict:
    data = json.loads(path.read_text(encoding="utf-8"))
    env = data.get("base_env")
    if env not in BOARDS:
        raise SystemExit(f"unknown base_env {env!r}; pick one of: {', '.join(BOARDS)}")
    merged = deep_merge(BOARDS[env]["defaults"], data)
    merged["base_env"] = env
    return merged


def pin_int(value, label: str) -> int:
    try:
        pin = int(value)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{label} must be a GPIO number") from exc
    return pin


def validate(cfg: dict) -> tuple[list[str], list[str]]:
    errors: list[str] = []
    warnings: list[str] = []
    env = cfg["base_env"]
    board = BOARDS[env]
    chip = board["chip"]
    valid = ESP32_PINS if chip == "esp32" else S3_PINS
    reserved = ESP32_RESERVED if chip == "esp32" else S3_RESERVED
    input_only = ESP32_INPUT_ONLY if chip == "esp32" else set()
    strapping = ESP32_STRAPPING if chip == "esp32" else S3_STRAPPING

    used: dict[int, str] = {}

    def take(pin_value, role: str, output: bool) -> None:
        try:
            pin = pin_int(pin_value, role)
        except ValueError as exc:
            errors.append(str(exc))
            return
        if pin not in valid:
            errors.append(f"{role}: GPIO {pin} is not a usable pin on {chip}")
            return
        if pin in reserved:
            errors.append(f"{role}: GPIO {pin} is reserved for {reserved[pin]}")
            return
        if output and pin in input_only:
            errors.append(f"{role}: GPIO {pin} is input-only")
            return
        if pin in used:
            errors.append(f"{role}: GPIO {pin} already used by {used[pin]}")
            return
        used[pin] = role
        if pin in strapping:
            warnings.append(f"{role}: GPIO {pin} is a strapping pin; keep it idle at reset")
        if pin in input_only:
            warnings.append(f"{role}: GPIO {pin} has no internal pull-up; fit an external resistor")

    i2s = cfg.get("i2s") or {}
    take(i2s.get("bck"), "I2S BCK", True)
    take(i2s.get("ws"), "I2S WS", True)
    take(i2s.get("data"), "I2S DATA", True)
    take(cfg.get("amp_en"), "amp enable / PDN", True)

    if board["tas"]:
        i2c = cfg.get("i2c") or {}
        take(i2c.get("sda"), "I2C SDA", True)
        take(i2c.get("scl"), "I2C SCL", True)
    elif cfg.get("i2c"):
        warnings.append("I2C pins are ignored on Amped images; the DAC is not I2C-controlled")

    led = cfg.get("ws2812") or {}
    if led.get("enabled"):
        take(led.get("pin"), "WS2812", True)
        count = int(led.get("count") or 0)
        duty = int(led.get("max_duty") or 0)
        if count < 1 or count > 64:
            errors.append("WS2812 count must be 1..64")
        if duty < 1 or duty > 100:
            errors.append("WS2812 max_duty must be 1..100")

    enc = cfg.get("encoder") or {}
    if enc.get("enabled"):
        take(enc.get("a"), "encoder A", False)
        take(enc.get("b"), "encoder B", False)
        take(enc.get("sw"), "encoder SW", False)

    btns = cfg.get("media_buttons") or {}
    if btns.get("enabled"):
        take(btns.get("prev"), "button previous", False)
        take(btns.get("pause"), "button pause", False)
        take(btns.get("next"), "button next", False)

    name = str(cfg.get("board_name") or "").strip()
    if not name:
        errors.append("board_name is empty")
    return errors, warnings


def gpio_macro(pin: int) -> str:
    return f"GPIO_NUM_{int(pin)}"


def write_overlay(cfg: dict) -> Path:
    board = BOARDS[cfg["base_env"]]
    led = cfg["ws2812"]
    enc = cfg["encoder"]
    btns = cfg["media_buttons"]
    lines = [
        "// Generated by docker/custom_build.py — do not edit by hand.",
        "#pragma once",
        "",
        "#undef HAL_BOARD_NAME",
        f'#define HAL_BOARD_NAME "{cfg["board_name"]}"',
        "",
        "#undef HAL_PIN_I2S_BCK",
        "#undef HAL_PIN_I2S_WS",
        "#undef HAL_PIN_I2S_DATA",
        f"#define HAL_PIN_I2S_BCK  {gpio_macro(cfg['i2s']['bck'])}",
        f"#define HAL_PIN_I2S_WS   {gpio_macro(cfg['i2s']['ws'])}",
        f"#define HAL_PIN_I2S_DATA {gpio_macro(cfg['i2s']['data'])}",
        "",
        "#undef HAL_PIN_AMP_EN",
        f"#define HAL_PIN_AMP_EN {gpio_macro(cfg['amp_en'])}",
        "",
    ]
    if board["tas"]:
        lines += [
            "#undef HAL_PIN_I2C_SDA",
            "#undef HAL_PIN_I2C_SCL",
            f"#define HAL_PIN_I2C_SDA {gpio_macro(cfg['i2c']['sda'])}",
            f"#define HAL_PIN_I2C_SCL {gpio_macro(cfg['i2c']['scl'])}",
            "",
        ]
    lines += [
        "#undef HAL_HAS_WS2812",
        f"#define HAL_HAS_WS2812 {1 if led.get('enabled') else 0}",
        "#undef HAL_PIN_WS2812",
        f"#define HAL_PIN_WS2812 {gpio_macro(led.get('pin') or 12)}",
        "#undef HAL_WS2812_COUNT",
        f"#define HAL_WS2812_COUNT {int(led.get('count') or 1)}",
        "#undef HAL_WS2812_MAX_DUTY",
        f"#define HAL_WS2812_MAX_DUTY {int(led.get('max_duty') or 50)}",
        "",
        "#undef HAL_HAS_ENCODER",
        f"#define HAL_HAS_ENCODER {1 if enc.get('enabled') else 0}",
        "#undef HAL_PIN_ENC_A",
        "#undef HAL_PIN_ENC_B",
        "#undef HAL_PIN_ENC_SW",
        f"#define HAL_PIN_ENC_A  {gpio_macro(enc.get('a') or 32)}",
        f"#define HAL_PIN_ENC_B  {gpio_macro(enc.get('b') or 33)}",
        f"#define HAL_PIN_ENC_SW {gpio_macro(enc.get('sw') or 14)}",
        "",
        "#undef HAL_HAS_MEDIA_BTNS",
        f"#define HAL_HAS_MEDIA_BTNS {1 if btns.get('enabled') else 0}",
        "#undef HAL_PIN_BTN_PREV",
        "#undef HAL_PIN_BTN_PAUSE",
        "#undef HAL_PIN_BTN_NEXT",
        f"#define HAL_PIN_BTN_PREV  {gpio_macro(btns.get('prev') or 16)}",
        f"#define HAL_PIN_BTN_PAUSE {gpio_macro(btns.get('pause') or 17)}",
        f"#define HAL_PIN_BTN_NEXT  {gpio_macro(btns.get('next') or 18)}",
        "",
    ]
    path = overlay_path()
    path.write_text("\n".join(lines), encoding="utf-8")
    return path


def find_pio() -> str:
    env_pio = os.environ.get("PIO")
    if env_pio:
        return env_pio
    found = shutil.which("pio")
    if found:
        return found
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR") or (Path.home() / ".platformio"))
    home = core / "penv" / "bin" / "pio"
    if home.is_file():
        return str(home)
    raise SystemExit("PlatformIO (pio) not found")


def run(cmd: list[str], cwd: Path) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


def build(cfg: dict, out_dir: Path) -> Path:
    errors, warnings = validate(cfg)
    for warning in warnings:
        print(f"warning: {warning}", flush=True)
    if errors:
        for error in errors:
            print(f"error: {error}", file=sys.stderr)
        raise SystemExit(2)

    overlay = write_overlay(cfg)
    print(f"wrote {overlay}", flush=True)
    env = cfg["base_env"]
    pio = find_pio()
    fw = firmware_dir()
    try:
        run([pio, "run", "-e", env], fw)
        run([pio, "run", "-e", env, "-t", "buildfs"], fw)
        run([sys.executable, "scripts/merge_factory.py", "--env", env], fw)
    finally:
        if overlay.exists():
            overlay.unlink()

    version = (fw / "version.txt").read_text(encoding="utf-8").strip().splitlines()[0]
    if version.startswith("v"):
        version = version[1:]
    slug = BOARDS[env]["slug"]
    src = fw / "dist" / f"pareto-amp-{slug}-v{version}.bin"
    if not src.is_file():
        raise SystemExit(f"factory image missing: {src}")
    out_dir.mkdir(parents=True, exist_ok=True)
    dest = out_dir / f"pareto-amp-custom-{slug}-v{version}.bin"
    shutil.copy2(src, dest)
    sha = src.with_suffix(src.suffix + ".sha256")
    if sha.is_file():
        shutil.copy2(sha, dest.with_suffix(dest.suffix + ".sha256"))
    meta = {
        "base_env": env,
        "slug": slug,
        "chip": BOARDS[env]["chip"],
        "flash_mb": BOARDS[env]["flash_mb"],
        "image": dest.name,
        "config": cfg,
    }
    (out_dir / "custom-build.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"factory: {dest}", flush=True)
    return dest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", nargs="?", help="JSON pin-out file")
    parser.add_argument("--validate-only", action="store_true")
    parser.add_argument("--out", default=str(repo_root() / "docker" / "out"))
    parser.add_argument("--list-boards", action="store_true")
    args = parser.parse_args()

    if args.list_boards:
        print(json.dumps({env: {"slug": b["slug"], "chip": b["chip"], "flash_mb": b["flash_mb"], "defaults": b["defaults"]} for env, b in BOARDS.items()}, indent=2))
        return 0
    if not args.config:
        parser.error("config JSON is required")

    cfg = load_config(Path(args.config))
    errors, warnings = validate(cfg)
    for warning in warnings:
        print(f"warning: {warning}")
    if errors:
        for error in errors:
            print(f"error: {error}", file=sys.stderr)
        return 2
    if args.validate_only:
        print("config ok")
        return 0
    build(cfg, Path(args.out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
