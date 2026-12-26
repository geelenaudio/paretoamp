#!/usr/bin/env python3
"""Container entry: UI by default, or a one-shot JSON build."""
from __future__ import annotations

import os
import sys
from pathlib import Path

# The builder lives next to this file in the image. The firmware tree is
# baked in at /src; a bind-mount of a local checkout can replace it.
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, "/opt/pareto-builder")

import custom_build  # noqa: E402
import server  # noqa: E402

OUT = os.environ.get("PARETO_OUT", "/out")


def require_firmware() -> None:
    marker = Path(os.environ.get("PARETO_ROOT", "/src")) / "pareto-amp" / "platformio.ini"
    if marker.is_file():
        return
    raise SystemExit(
        "firmware sources are missing at "
        f"{marker.parent}. Use the published builder image, or mount a "
        "Pareto Amp checkout at /src."
    )


def main() -> int:
    args = sys.argv[1:]
    if not args or args[0] in ("ui", "serve"):
        require_firmware()
        server.main()
        return 0
    if args[0] in ("-h", "--help", "help"):
        print(
            "usage:\n"
            "  docker run ... paretoamp-builder            # localhost UI on :8080\n"
            "  docker run ... paretoamp-builder build cfg.json\n"
            "  docker run ... paretoamp-builder validate cfg.json\n"
            "  docker run ... paretoamp-builder list-boards\n"
        )
        return 0
    if args[0] == "list-boards":
        sys.argv = ["custom_build.py", "--list-boards"]
        return custom_build.main()
    if args[0] == "validate" and len(args) == 2:
        sys.argv = ["custom_build.py", "--validate-only", args[1]]
        return custom_build.main()
    if args[0] == "build" and len(args) == 2:
        require_firmware()
        sys.argv = ["custom_build.py", "--out", OUT, args[1]]
        return custom_build.main()
    print("unknown command; try --help", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
