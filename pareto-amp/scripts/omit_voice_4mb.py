"""Keep 4 MB SPIFFS under the 832 KB partition by omitting voice MP3s.

`partitions_4mb.csv` gives SPIFFS 0xD0000 bytes. The gzipped SPA plus the
eight voice clips overflow that budget. Missing clips are non-fatal
(`idf_voice_cache.cpp` logs a WARN and continues).

The clips stay in `data/audio/` for every other env. This pre-script moves
them aside for the 4 MB env and restores them when the process exits.
"""

from __future__ import annotations

import atexit
import shutil
from pathlib import Path

try:
    Import("env")  # noqa: F821 — provided by PlatformIO
    PROJECT_DIR = Path(env["PROJECT_DIR"])  # noqa: F821
    PIOENV = str(env["PIOENV"])  # noqa: F821
except Exception:
    PROJECT_DIR = Path(__file__).resolve().parent.parent
    PIOENV = ""

AUDIO = PROJECT_DIR / "data" / "audio"
STASH = PROJECT_DIR / ".pio" / "audio-stash-4mb"


def _restore() -> None:
    if STASH.is_dir() and not AUDIO.exists():
        shutil.move(str(STASH), str(AUDIO))


def omit_voice() -> None:
    if PIOENV and "4mb" not in PIOENV:
        return
    STASH.parent.mkdir(parents=True, exist_ok=True)
    _restore()
    if AUDIO.is_dir():
        if STASH.exists():
            shutil.rmtree(STASH)
        shutil.move(str(AUDIO), str(STASH))
        print("[omit_voice_4mb] stashed data/audio for 4 MB SPIFFS")
    atexit.register(_restore)


omit_voice()
