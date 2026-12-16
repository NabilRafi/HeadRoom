#!/usr/bin/env python3
"""Prints the PID and the name of the process that owns the active window, at every change.

    .venv/bin/python tools/fgwatch.py           until Ctrl+C
    .venv/bin/python tools/fgwatch.py --once    once, e.g. for: headroomd --fg $(... --once)
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "gui"))

from Xlib.error import DisplayError  # noqa: E402

from headroom_gui.fg_detect import ActiveWindow  # noqa: E402


def name_of(pid):
    try:
        return Path(f"/proc/{pid}/comm").read_text().strip()
    except OSError:
        return "?"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--once", action="store_true", help="print only the PID, and exit")
    args = parser.parse_args()
    try:
        window = ActiveWindow()
    except DisplayError as reason:
        print(f"fgwatch: no X11 display: {reason}", file=sys.stderr)
        return 1
    if args.once:
        pid = window.pid()
        if pid is not None:
            print(pid)
        return 0 if pid is not None else 1
    last = -1
    while True:
        pid = window.pid()
        if pid != last:
            print(f"{pid} {name_of(pid)}" if pid is not None else "unknown", flush=True)
        last = pid
        window.wait_for_change()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
