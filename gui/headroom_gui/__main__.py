"""Starts the GUI. From the folder gui/:  ../.venv/bin/python -m headroom_gui"""

import argparse
import signal
import sys
import traceback

import pyqtgraph
from PyQt6.QtWidgets import QApplication

from .app import MainWindow


def main():
    parser = argparse.ArgumentParser(prog="headroom_gui", description="Headroom's window")
    parser.add_argument("--user", action="store_true",
                        help="user mode: do not try to start headroomd as root")
    parser.add_argument("--font-size", type=int, default=10, help="for a demo on a big screen (10)")
    args = parser.parse_args()

    signal.signal(signal.SIGINT, signal.SIG_DFL)  # Ctrl+C ends us, and that ends the daemon
    sys.excepthook = lambda *error: traceback.print_exception(*error)  # PyQt would abort
    pyqtgraph.setConfigOptions(antialias=True)
    app = QApplication(sys.argv[:1])
    app.setStyle("Fusion")
    font = app.font()
    font.setPointSize(args.font_size)
    app.setFont(font)
    window = MainWindow(as_root=not args.user)
    window.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
