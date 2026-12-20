"""Which process is the foreground app? (SPEC F3)

Used by the window (app.py) and by the web bridge (headroom_web). It needs only QtCore, so it also
works in a program without a window.
"""

import os
from pathlib import Path

from PyQt6.QtCore import QObject, QSocketNotifier, pyqtSignal
from Xlib.error import DisplayError

from .fg_detect import ActiveWindow


class Foreground(QObject):
    """Which process is the foreground app? The owner of the active window, or the one that the user
    has marked. Our own window does not count: whoever looks at Headroom wants to see what it does
    for the app behind it."""
    changed = pyqtSignal(int)  # its PID

    def __init__(self, parent=None):
        super().__init__(parent)
        self.marked = None  # PID that the user has marked
        self._behind = 0  # PID of the last active window that was not ours, 0: none so far
        try:
            self._window = ActiveWindow()
        except DisplayError:
            return  # no X11, e.g. Wayland: the user has to mark the app
        self._notifier = QSocketNotifier(self._window.fileno(), QSocketNotifier.Type.Read, self)
        self._notifier.activated.connect(self._x_server_has_news)
        self._look()

    @property
    def pid(self):
        return self.marked or self._behind

    def mark(self, pid):
        """Makes this process the foreground app. None: follow the active window."""
        self.marked = pid
        self.changed.emit(self.pid)

    def _x_server_has_news(self):
        if self._window.wait_for_change(timeout=0):
            self._look()

    def _look(self):
        pid = self._window.pid()
        if pid not in (None, os.getpid(), self._behind):
            self._behind = pid
            self.changed.emit(self.pid)


def name_of(pid):
    """A text for this process: its name and its PID."""
    try:
        return f"{Path(f'/proc/{pid}/comm').read_text().strip()} ({pid})"
    except OSError:
        return "none"  # it has ended, or there was none
