"""The main window: it connects the daemon, the live measurements and the views."""

import os
from pathlib import Path

from PyQt6.QtCore import QObject, QSocketNotifier, Qt, pyqtSignal
from PyQt6.QtWidgets import (QCheckBox, QHBoxLayout, QLabel, QMainWindow, QPushButton, QSlider,
                             QSplitter, QTabWidget, QVBoxLayout, QWidget)
from Xlib.error import DisplayError

from . import style
from .daemon_client import DaemonClient
from .fg_detect import ActiveWindow
from .live import Demo, Load, Probe, new_folder
from .views.bench_view import BenchView
from .views.latency_plot import LatencyPlot
from .views.process_table import ProcessTable
from .views.system_panel import SystemPanel

PERIODS_MS = (50, 100, 200, 500, 1000)  # what the slider can choose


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


class MainWindow(QMainWindow):
    def __init__(self, as_root=True):
        super().__init__()
        self.setWindowTitle("Headroom")
        self.setStyleSheet(style.SHEET)
        self._as_root = as_root
        self.client = DaemonClient(self)
        self.foreground = Foreground(self)
        self.load, self.probe = Load(self), Probe(self)
        self.demo = Demo(self.client, self.load, self.probe, self)
        self._before_demo = self._marked_before_probe = None

        self._make_widgets()
        self._arrange()
        self._connect()
        self._running_changed(False)
        self.client.start(as_root)

    # ---- the window ----

    def _make_widgets(self):
        self.optimizer = QPushButton(checkable=True, objectName="optimizer")
        self.dry_run = QCheckBox("Dry run")
        self.dry_run.setToolTip("Only report what would be done, and change nothing")
        self.period = QSlider(Qt.Orientation.Horizontal, maximum=len(PERIODS_MS) - 1, pageStep=1)
        self.period.setValue(PERIODS_MS.index(200))
        self.period.setFixedWidth(110)
        self.period_text = QLabel()
        self.foreground_text = QLabel()
        self.start_button = QPushButton("Start headroomd")
        self.demo_button = QPushButton("Run live demo")
        self.demo_button.setToolTip("Full load on all CPUs: 20 s without Headroom, then 20 s with it")
        self.load_button = QPushButton(checkable=True)
        self.load_button.setToolTip("stressgen: 2 CPU-bound processes for each CPU")
        self.probe_button = QPushButton(checkable=True)
        self.probe_button.setToolTip("latprobe: stands for an interactive program. It is made the\n"
                                     "foreground app and wants to draw a frame every 5 ms.")
        self.result = QLabel(wordWrap=True)
        self.table, self.plot = ProcessTable(), LatencyPlot()
        self.panel, self.bench = SystemPanel(), BenchView()

    def _arrange(self):
        top = QHBoxLayout()
        for widget in (self.optimizer, self.start_button, self.dry_run, QLabel("  Sample every"),
                       self.period, self.period_text):
            top.addWidget(widget)
        top.addStretch()
        top.addWidget(self.foreground_text)
        top.addWidget(self.demo_button)

        buttons = QHBoxLayout()
        buttons.addWidget(self.load_button)
        buttons.addWidget(self.probe_button)
        buttons.addStretch()
        right = QWidget()
        column = QVBoxLayout(right)
        column.setContentsMargins(6, 0, 0, 0)
        column.addLayout(buttons)
        column.addWidget(self.result)
        column.addWidget(self.plot, 1)
        column.addWidget(self.panel)
        live = QSplitter()
        live.addWidget(self.table)
        live.addWidget(right)
        live.setSizes([690, 520])

        tabs = QTabWidget()
        tabs.addTab(live, "Live")
        tabs.addTab(self.bench, "Benchmark")
        middle = QWidget()
        layout = QVBoxLayout(middle)
        layout.addLayout(top)
        layout.addWidget(tabs)
        self.setCentralWidget(middle)
        self.resize(1240, 660)

    def _connect(self):
        send = self.client.send
        self.optimizer.clicked.connect(lambda on: send("enable" if on else "disable"))
        self.dry_run.clicked.connect(lambda on: send("dryrun on" if on else "dryrun off"))
        self.period.valueChanged.connect(lambda i: send(f"period {PERIODS_MS[i]}"))
        self.start_button.clicked.connect(lambda: self.client.start(self._as_root))
        self.table.foreground_chosen.connect(self.foreground.mark)
        self.table.foreground_released.connect(lambda: self.foreground.mark(None))
        self.foreground.changed.connect(lambda pid: send(f"fg {pid}"))

        self.client.updated.connect(self._show_state)
        self.client.active_changed.connect(self.plot.set_active)
        self.client.running_changed.connect(self._running_changed)

        self.load_button.clicked.connect(lambda on: self.load.start() if on else self.load.stop())
        self.probe_button.clicked.connect(
            lambda on: self.probe.start(new_folder() / "probe.csv") if on else self.probe.stop())
        self.load.running_changed.connect(self._show_tools)
        self.probe.running_changed.connect(self._probe_changed)
        self.probe.frames.connect(self.plot.add_frames)

        self.demo_button.clicked.connect(self._start_or_stop_demo)
        self.demo.ended.connect(self._demo_ended)
        self.demo.said.connect(self.result.setText)
        for speaker in (self.client.message, self.load.failed, self.probe.failed):
            speaker.connect(self.statusBar().showMessage)

    # ---- what has changed ----

    def _running_changed(self, running):
        self.start_button.setHidden(running)
        self.optimizer.setHidden(not running)
        self._show_tools()
        if running:
            self.client.send(f"fg {self.foreground.pid}")
        else:
            self.demo.stop()

    def _show_state(self):
        status = self.client.status
        on = status.get("enabled", False)
        self.optimizer.setChecked(on)
        self.optimizer.setText(f"Optimizer {'ON' if on else 'OFF'}")
        self.dry_run.setChecked(status.get("dry_run", False))
        self.period_text.setText(f"{status['period_ms']} ms" if status else "")
        self.foreground_text.setText(f"Foreground app: {name_of(status.get('fg_pid'))}   ")
        self.table.show_processes(self.client.processes)
        self.panel.show_state(self.client)

    def _show_tools(self):
        """Who runs, and what can be clicked? During the demo only the button that stops it."""
        idle = not self.demo.running
        for button, tool, name in ((self.load_button, self.load, "background load"),
                                   (self.probe_button, self.probe, "latency probe")):
            button.setEnabled(idle)
            button.setChecked(tool.running)
            button.setText(f"{'Stop' if tool.running else 'Start'} {name}")
        for widget in (self.optimizer, self.dry_run, self.period):
            widget.setEnabled(idle and self.client.running)
        self.demo_button.setEnabled(self.client.running)
        self.demo_button.setText("Run live demo" if idle else "Stop the demo")

    def _probe_changed(self, running):
        if running:
            self._marked_before_probe = self.foreground.marked
            self.plot.restart()
            self.foreground.mark(self.probe.pid)
        else:
            self.foreground.mark(self._marked_before_probe)
        self._show_tools()

    # ---- the demo ----

    def _start_or_stop_demo(self):
        if self.demo.running:
            self.demo.stop()
            return
        self.load.stop(wait=True)
        self.probe.stop(wait=True)
        status = self.client.status
        self._before_demo = ("enable" if status["enabled"] else "disable",
                             "dryrun on" if status["dry_run"] else "dryrun off")
        self.client.send("dryrun off")
        self.demo.start()
        self._show_tools()

    def _demo_ended(self):
        for command in self._before_demo:
            self.client.send(command)
        self._show_tools()

    def closeEvent(self, event):
        self.demo.stop()
        self.load.stop(wait=True)
        self.probe.stop(wait=True)
        self.client.stop()
        super().closeEvent(event)
