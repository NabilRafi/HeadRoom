"""The live latency graphs: how late is an interactive program, with and without Headroom?"""

import math
import time
from collections import deque

import numpy as np
import pyqtgraph as pg
from PyQt6.QtGui import QColor
from PyQt6.QtWidgets import QLabel, QVBoxLayout, QWidget

from .. import style
from ..live import p99

WINDOW_S = 2  # each point is the p99 of the frames of the last 2 s
POINT_EVERY_S = 0.35  # at least; the probe sends its frames about every 0.2 s
VISIBLE_S, SCROLL_S = 60, 10
TOPS_MS = (20, 40, 100, 200, 400, 1000, 2000, 4000, 10000)  # possible ends of the vertical axis
GRID_LINES = 4

# column of the frames, title, explanation
GRAPHS = (
    (2, "Waiting for a CPU, p99",
     "Time in the run queue before each frame: the part that the scheduler decides"),
    (1, "Lateness of a frame, p99",
     "How much later than planned the probe wakes up. Apart from the wait for a CPU this contains\n"
     "delays from outside, e.g. when the host runs something else than this virtual machine."),
)


class Graph(pg.PlotWidget):
    """One line over time. It is blue where the optimizer was on, and orange where it was off.

    The limits of the axes change in steps. So most of the time only the line has to be painted again,
    which costs a tenth of painting everything.
    """

    def __init__(self, with_time_axis):
        super().__init__(background=style.SURFACE)
        self.setMouseEnabled(x=False, y=False)
        self.setMenuEnabled(False)
        self.hideButtons()
        self.plotItem.layout.setContentsMargins(0, 8, 8, 0 if with_time_axis else 8)
        self._left = self.getAxis("left")
        self._left.setWidth(44)
        for side in ("left", "bottom"):
            self.getAxis(side).setPen(style.AXIS)
            self.getAxis(side).setTextPen(style.SOFT)
        if with_time_axis:
            self.setLabel("bottom", "seconds", color=style.SOFT)
        else:
            self.hideAxis("bottom")
        self._grid = [pg.InfiniteLine(angle=0, pen=style.GRID) for _ in range(GRID_LINES)]
        for line in self._grid:
            line.setZValue(-20)
            self.addItem(line, ignoreBounds=True)
        self._lines = {on: self.plot(pen=pg.mkPen(color, width=2), connect="finite")
                       for on, color in ((True, style.ON), (False, style.OFF))}
        self._shades = []
        self.clear_data()

    def clear_data(self):
        for line in self._lines.values():
            line.setData([], [])
        for shade in self._shades:
            self.removeItem(shade)
        self._shades = []
        self._limits = None
        self._set_limits(0, TOPS_MS[0])

    def _set_limits(self, start, top):
        """Shows the time from start on, and values from 0 to top."""
        if (start, top) == self._limits:
            return
        self._limits = (start, top)
        self.setXRange(start, start + VISIBLE_S, padding=0)
        self.setYRange(0, top, padding=0)
        values = [top * (i + 1) / GRID_LINES for i in range(GRID_LINES)]
        self._left.setTicks([[(value, f"{value:g}") for value in [0, *values]]])
        for line, value in zip(self._grid, values):
            line.setValue(value)

    def draw(self, t, values, on):
        """values in ms; on tells for each point whether the optimizer was on."""
        for state, line in self._lines.items():
            # A line also goes to the first point after a switch, so that there is no gap.
            mine = on == state
            mine[1:] |= mine[:-1]
            line.setData(t, np.where(mine, values, np.nan))
        start = SCROLL_S * math.ceil(max(0, t[-1] - VISIBLE_S) / SCROLL_S)
        highest = values[t >= start].max()
        self._set_limits(start, next((top for top in TOPS_MS if top >= highest), TOPS_MS[-1]))

    def shade(self, periods):
        """Marks the periods (start, end) in which the optimizer was on."""
        while len(self._shades) < len(periods):
            color = QColor(style.ON)
            color.setAlphaF(0.1)
            shade = pg.LinearRegionItem(movable=False, brush=color, pen=pg.mkPen(None))
            shade.setZValue(-10)
            self.addItem(shade, ignoreBounds=True)
            self._shades.append(shade)
        for shade, period in zip(self._shades, periods):
            if shade.getRegion() != tuple(period):
                shade.setRegion(period)


class LatencyPlot(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(2)
        legend = QLabel(f"<span style='color:{style.OFF}'>\N{BLACK SQUARE}</span> Linux default "
                        f"&nbsp; <span style='color:{style.ON}'>\N{BLACK SQUARE}</span> Headroom on")
        layout.addWidget(legend)
        self._titles, self._graphs = [], []
        for _, title, explanation in GRAPHS:
            label, graph = QLabel(title), Graph(with_time_axis=title == GRAPHS[-1][1])
            label.setToolTip(explanation)
            graph.setToolTip(explanation)
            layout.addWidget(label)
            layout.addWidget(graph, 1)
            self._titles.append(label)
            self._graphs.append(graph)
        self._active = False
        self.restart()

    def restart(self):
        """A new run of the probe begins."""
        self._start = time.monotonic()  # the clock of the probe (CLOCK_MONOTONIC)
        self._recent = deque()
        self._points = deque(maxlen=4 * VISIBLE_S)  # time, p99 lateness, p99 wait, optimizer on?
        self._periods = [[0, 0]] if self._active else []
        for graph in self._graphs:
            graph.clear_data()
        self._show_titles()

    def set_active(self, active):
        """The optimizer has been switched on or off."""
        now = time.monotonic() - self._start
        if active and not self._active:
            self._periods.append([now, now])
        elif self._active and not active and self._periods:
            self._periods[-1][1] = now
        self._active = active

    def add_frames(self, frames):
        """frames: an array with one row per frame: time in s, then lateness and wait in us."""
        self._recent.append(frames)
        now = max(0, time.monotonic() - self._start)
        if self._points and now < self._points[-1][0] + POINT_EVERY_S:
            return
        newest = frames[-1, 0]
        while len(self._recent) > 1 and self._recent[0][-1, 0] < newest - WINDOW_S:
            self._recent.popleft()
        window = np.concatenate(self._recent)
        window = window[window[:, 0] > newest - WINDOW_S]
        self._points.append((now, p99(window[:, 1]) / 1000, p99(window[:, 2]) / 1000, self._active))
        if self._active and self._periods:
            self._periods[-1][1] = now

        points = np.array(self._points, dtype=float)
        points = points[points[:, 0] >= now - VISIBLE_S - 1]
        for graph, (column, _, _) in zip(self._graphs, GRAPHS):
            graph.draw(points[:, 0], points[:, column], points[:, 3] > 0)
            graph.shade(self._periods)
        self._show_titles()

    def _show_titles(self):
        for label, (column, title, _) in zip(self._titles, GRAPHS):
            value = f": <b>{self._points[-1][column]:.1f} ms</b>" if self._points else ""
            label.setText(title + value)
