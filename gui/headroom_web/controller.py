"""The web bridge, Qt side: the parts of the window (headroom_gui) without a window.

The daemon client, the foreground app, the background load, the latency probe and the demo are the
classes of headroom_gui. What they report becomes events for the web pages (hub.py), and what a page asks
for becomes a command for the daemon. The steps are those of the window (headroom_gui/app.py), so both
front ends behave alike. Like the window, the bridge never changes a priority itself: only headroomd does.

Everything here runs in the Qt thread. The HTTP threads only call ask(), which hands the request over
through a queued signal and waits for the answer.
"""

import time
from collections import deque
from concurrent.futures import Future

import numpy as np
from PyQt6.QtCore import QObject, Qt, pyqtSignal

from headroom_gui.daemon_client import DaemonClient
from headroom_gui.foreground import Foreground, name_of
from headroom_gui.live import Demo, Load, Probe, new_folder, p99

PERIODS_MS = (50, 100, 200, 500, 1000)  # as the slider of the window
# The points of the live graphs, as in headroom_gui/views/latency_plot.py:
WINDOW_S = 2  # each point is the p99 of the frames of the last 2 s
POINT_EVERY_S = 0.35  # at least
VISIBLE_S = 60  # a page shows the last minute


class Refused(Exception):
    """The request makes no sense now, e.g. switching the optimizer during the demo."""


class Unknown(Exception):
    """There is no such request."""


def switch(body):
    """The value of "on" in a request."""
    if not isinstance(body, dict) or not isinstance(body.get("on"), bool):
        raise ValueError('expected {"on": true} or {"on": false}')
    return body["on"]


class RollingP99:
    """The points of the live graphs from the frames of the probe, as LatencyPlot.add_frames()."""

    def __init__(self):
        self.restart()

    def restart(self):
        self._start = time.monotonic()  # the clock of the probe (CLOCK_MONOTONIC)
        self._recent = deque()
        self._last = None  # when the last point was made

    def add(self, frames, on):
        """frames: one row per frame: time in s, then lateness and wait in us. A new point, or None if
        the last one is too recent."""
        self._recent.append(frames)
        now = max(0.0, time.monotonic() - self._start)
        if self._last is not None and now < self._last + POINT_EVERY_S:
            return None
        newest = frames[-1, 0]
        while len(self._recent) > 1 and self._recent[0][-1, 0] < newest - WINDOW_S:
            self._recent.popleft()
        window = np.concatenate(self._recent)
        window = window[window[:, 0] > newest - WINDOW_S]
        self._last = now
        return {"t": round(now, 2), "lateness_ms": round(p99(window[:, 1]) / 1000, 3),
                "wait_ms": round(p99(window[:, 2]) / 1000, 3), "on": on}


class Controller(QObject):
    _asked = pyqtSignal(object)  # a request from an HTTP thread: (action, body, future)

    def __init__(self, hub, as_root=True, parent=None):
        super().__init__(parent)
        self.hub = hub
        self._as_root = as_root
        self.client = DaemonClient(self)
        self.foreground = Foreground(self)
        self.load, self.probe = Load(self), Probe(self)
        self.demo = Demo(self.client, self.load, self.probe, self)
        self._points = RollingP99()
        self._sent = None  # the processes of the last event
        self._before_demo = self._marked_before_probe = None
        self._demo_text = ""
        self._actions = {"daemon": self._start_daemon, "optimizer": self._switch_optimizer,
                         "dry-run": self._switch_dry_run, "period": self._set_period,
                         "foreground": self._mark_foreground, "load": self._switch_load,
                         "probe": self._switch_probe, "demo": self._switch_demo}
        self._asked.connect(self._do, Qt.ConnectionType.QueuedConnection)
        self._connect()
        self._send_status()
        self._send_tools()
        self._demo_phase(None, 0)
        self.hub.publish("latency_reset", {"window_s": WINDOW_S, "visible_s": VISIBLE_S})
        self.client.start(as_root)

    def _connect(self):
        client = self.client
        client.updated.connect(self._send_status)
        client.running_changed.connect(self._running_changed)
        client.message.connect(self._message)
        self.foreground.changed.connect(lambda pid: client.send(f"fg {pid}"))
        for tool in (self.load, self.probe):
            tool.running_changed.connect(self._send_tools)
            tool.failed.connect(self._message)
        self.probe.running_changed.connect(self._probe_changed)
        self.probe.frames.connect(self._frames)
        self.demo.said.connect(self._demo_said)
        self.demo.phase_changed.connect(self._demo_phase)
        self.demo.ended.connect(self._demo_ended)

    def stop(self):
        """Ends what was started; headroomd gives every process its own settings back."""
        self.demo.stop()
        self.load.stop(wait=True)
        self.probe.stop(wait=True)
        self.client.stop()

    # ---- requests of the pages ----

    def ask(self, action, body, timeout=10):
        """For the HTTP threads: hands the request to the Qt thread and waits for the answer. Raises
        Unknown, ValueError (a wrong body) or Refused."""
        future = Future()
        self._asked.emit((action, body, future))
        return future.result(timeout)

    def _do(self, request):
        action, body, future = request
        try:
            if action not in self._actions:
                raise Unknown(f"there is no request {action!r}")
            self._actions[action](body)
        except Exception as error:  # the HTTP thread decides what the page gets to hear
            future.set_exception(error)
        else:
            future.set_result(True)

    def _settable(self):
        """Settings of the daemon can be changed when it runs, and not during the demo."""
        if not self.client.running:
            raise Refused("headroomd is not running")
        if self.demo.running:
            raise Refused("not during the demo")

    def _start_daemon(self, body):
        if not switch(body):
            raise Refused("headroomd ends with the bridge")
        if not self.client.running:
            self.client.start(self._as_root)

    def _switch_optimizer(self, body):
        on = switch(body)
        self._settable()
        self.client.send("enable" if on else "disable")

    def _switch_dry_run(self, body):
        on = switch(body)
        self._settable()
        self.client.send("dryrun on" if on else "dryrun off")

    def _set_period(self, body):
        ms = body.get("ms") if isinstance(body, dict) else None
        if type(ms) is not int or ms not in PERIODS_MS:
            raise ValueError(f"ms must be one of {', '.join(map(str, PERIODS_MS))}")
        self._settable()
        self.client.send(f"period {ms}")

    def _mark_foreground(self, body):
        """A PID: this process is the foreground app. null: follow the active window again."""
        pid = body.get("pid", 0) if isinstance(body, dict) else 0
        if pid is not None and (type(pid) is not int or pid <= 0):
            raise ValueError('expected {"pid": <a PID>} or {"pid": null}')
        self.foreground.mark(pid)

    def _switch_load(self, body):
        on = switch(body)
        if self.demo.running:
            raise Refused("not during the demo")
        if on and not self.load.running:
            self.load.start()
        elif not on:
            self.load.stop()

    def _switch_probe(self, body):
        on = switch(body)
        if self.demo.running:
            raise Refused("not during the demo")
        if on and not self.probe.running:
            self.probe.start(new_folder() / "probe.csv")
        elif not on:
            self.probe.stop()

    def _switch_demo(self, body):
        """As MainWindow._start_or_stop_demo(): the demo starts from a clean state, and afterwards the
        optimizer is as it was before."""
        if not switch(body):
            self.demo.stop()
            return
        if self.demo.running:
            raise Refused("the demo is already running")
        if not self.client.running:
            raise Refused("headroomd is not running")
        self.load.stop(wait=True)
        self.probe.stop(wait=True)
        status = self.client.status
        self._before_demo = ("enable" if status["enabled"] else "disable",
                             "dryrun on" if status["dry_run"] else "dryrun off")
        self.client.send("dryrun off")
        self.demo.start()
        self._send_tools()

    # ---- what has changed: events for the pages ----

    def _send_status(self):
        client, line = self.client, self.client.status
        fg_pid = line.get("fg_pid") or 0
        self.hub.publish("status", {
            "running": client.running, "mode": line.get("mode"),
            "enabled": line.get("enabled", False), "dry_run": line.get("dry_run", False),
            "active": client.active, "period_ms": line.get("period_ms"),
            "fg_pid": fg_pid, "fg_name": name_of(fg_pid) if fg_pid else "none",
            "reserved_cpu": line.get("reserved_cpu"), "changes": line.get("changes"),
            "overhead_pct": line.get("overhead_pct"), "dropped": line.get("dropped"),
            "skipped": line.get("skipped"), "cpus": client.cpus, "cpu_pressure": client.cpu_pressure,
            "t": line.get("t")})
        if client.processes is not self._sent:  # new once a second
            self._sent = client.processes
            self.hub.publish("processes", {"t": line.get("t"),
                                           "list": list(client.processes.values())})

    def _send_tools(self, *_):
        self.hub.publish("tools", {"load": self.load.running, "probe": self.probe.running,
                                   "probe_pid": self.probe.pid if self.probe.running else None,
                                   "demo": self.demo.running})

    def _running_changed(self, running):
        if running:
            self.client.send(f"fg {self.foreground.pid}")
        else:
            self.demo.stop()
        self._send_tools()

    def _probe_changed(self, running):
        """While the probe runs, it is the foreground app (as MainWindow._probe_changed())."""
        if running:
            self._marked_before_probe = self.foreground.marked
            self._points.restart()
            self.hub.publish("latency_reset", {"window_s": WINDOW_S, "visible_s": VISIBLE_S})
            self.foreground.mark(self.probe.pid)
        else:
            self.foreground.mark(self._marked_before_probe)

    def _frames(self, frames):
        point = self._points.add(frames, self.client.active)
        if point is not None:
            self.hub.publish("latency_point", point)

    def _demo_said(self, text):
        self._demo_text = text  # the demo says it just before the phase begins

    def _demo_phase(self, phase, seconds):
        self.hub.publish("demo", {"running": self.demo.running, "phase": phase, "phase_s": seconds,
                                  "text": self._demo_text,
                                  "result": self.demo.result if phase == "done" else None})

    def _demo_ended(self):
        for command in self._before_demo or ():
            self.client.send(command)
        self._send_tools()

    def _message(self, text):
        self.hub.publish("message", {"text": text, "t": time.time()})
