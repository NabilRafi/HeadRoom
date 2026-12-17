"""Which process owns the active window? (SPEC F3; X11 only)

The window manager writes the active window into the property _NET_ACTIVE_WINDOW of the root window,
and programs write their PID into the property _NET_WM_PID of their own windows (Extended Window
Manager Hints, https://specifications.freedesktop.org/wm-spec/). Under Wayland no program may ask
for the active window; there the user marks the foreground app by hand.
"""

import select
import socket

from Xlib import X, display, error


class ActiveWindow:
    def __init__(self, display_name=None):
        """Connects to the X server; raises Xlib.error.DisplayError if there is none."""
        self._display = display.Display(display_name)
        self._root = self._display.screen().root
        self._active = self._display.intern_atom("_NET_ACTIVE_WINDOW")
        self._pid = self._display.intern_atom("_NET_WM_PID")
        self._machine = self._display.intern_atom("WM_CLIENT_MACHINE")
        self._root.change_attributes(event_mask=X.PropertyChangeMask)
        self._display.flush()

    def fileno(self):
        """Readable when the X server has something to say, for QSocketNotifier or select()."""
        return self._display.fileno()

    def _property(self, window, atom):
        """The value of a property, or None if the window does not have it."""
        prop = window.get_full_property(atom, X.AnyPropertyType)
        return prop.value if prop is not None and len(prop.value) > 0 else None

    def pid(self):
        """PID of the process that owns the active window, or None if nobody can tell."""
        try:
            active = self._property(self._root, self._active)
            if active is None or active[0] == 0:
                return None
            window = self._display.create_resource_object("window", active[0])
            pid = self._property(window, self._pid)
            machine = self._property(window, self._machine)
        except error.XError:
            return None  # the window has just been closed
        if machine is not None and bytes(machine).decode("latin-1") != socket.gethostname():
            return None  # a program on another computer (ssh -X): its PID means nothing here
        return int(pid[0]) if pid is not None else None

    def wait_for_change(self, timeout=None):
        """Waits until another window may have become active. Returns False after the timeout."""
        while True:
            while self._display.pending_events():
                event = self._display.next_event()
                if event.type == X.PropertyNotify and event.atom == self._active:
                    return True
            if not select.select([self._display.fileno()], [], [], timeout)[0]:
                return False
