"""Starts the web bridge. From the folder gui/:  ../.venv/bin/python -m headroom_web

It starts headroomd as the window does, and shows the web page gui/web/index.html (or gui/web/basic.html
if there is none) on http://localhost:8323, together with its events. Ctrl+C, kill, or the end of the SSH
session that started it ends the bridge, and headroomd gives every process its own settings back.
"""

import argparse
import signal
import socket
import sys
import threading
import traceback
from pathlib import Path

from PyQt6.QtCore import QCoreApplication, QSocketNotifier

from headroom_gui import live

from .controller import Controller
from .hub import Hub
from .server import Server

WEB = Path(__file__).resolve().parents[1] / "web"
PORT = 8323  # CSE323


def main():
    parser = argparse.ArgumentParser(prog="headroom_web",
                                     description="Headroom's web page and its bridge to headroomd")
    parser.add_argument("--port", type=int, default=PORT, help=f"port on 127.0.0.1 ({PORT})")
    parser.add_argument("--page", type=Path,
                        help="the page to show at / (gui/web/index.html, or else gui/web/basic.html)")
    parser.add_argument("--results", type=Path, default=live.RESULTS,
                        help="where live runs go and benchmarks are read from (bench/results)")
    parser.add_argument("--user", action="store_true",
                        help="user mode: do not try to start headroomd as root")
    args = parser.parse_args()

    sys.excepthook = lambda *error: traceback.print_exception(*error)  # PyQt would abort
    live.RESULTS = args.results.resolve()
    page = args.page or (WEB / "index.html" if (WEB / "index.html").exists() else WEB / "basic.html")
    app = QCoreApplication(sys.argv[:1])
    hub = Hub()
    try:
        server = Server(args.port, hub, {"/": page, "/basic": WEB / "basic.html"})
    except OSError as error:
        print(f"headroom_web: cannot listen on port {args.port}: {error.strerror}", file=sys.stderr)
        return 1
    server.controller = controller = Controller(hub, as_root=not args.user)
    threading.Thread(target=server.serve_forever, name="http", daemon=True).start()
    keep = end_on_signals(app)
    print(f"headroom_web: open http://localhost:{args.port} (page: {page.name}). "
          "Ctrl+C ends Headroom.", flush=True)
    app.exec()
    controller.stop()  # headroomd gives every process its own settings back
    hub.close()
    server.shutdown()
    server.server_close()
    del keep
    return 0


def end_on_signals(app):
    """Ctrl+C, kill and the end of the SSH session stop the Qt loop, so that main() cleans up.

    Python runs a signal handler only between two of its own steps, and Qt's loop is not one. So the
    signal also wakes the loop: the C part of the handler writes the signal's number into a socket
    (signal.set_wakeup_fd), Qt sees that it can be read, and Python then runs the handler.
    """
    reader, writer = socket.socketpair()
    reader.setblocking(False)
    writer.setblocking(False)
    signal.set_wakeup_fd(writer.fileno())
    notifier = QSocketNotifier(reader.fileno(), QSocketNotifier.Type.Read)
    notifier.activated.connect(lambda: reader.recv(64))
    for number in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, lambda *_: app.quit())
    return reader, writer, notifier  # they must live as long as the loop


if __name__ == "__main__":
    sys.exit(main())
