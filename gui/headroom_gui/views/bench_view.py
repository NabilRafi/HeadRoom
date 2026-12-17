"""The results of a benchmark: the same figures as in the report.

bench/plot.py draws them, from the raw measurements in the results folder. It runs as a program of its
own in the background, so the window does not freeze.
"""

import sys
from pathlib import Path

from PyQt6.QtCore import QProcess, Qt
from PyQt6.QtGui import QPixmap
from PyQt6.QtWidgets import (QComboBox, QFileDialog, QHBoxLayout, QLabel, QPushButton, QScrollArea,
                             QVBoxLayout, QWidget)

from ..live import RESULTS, ROOT

FIGURES = (  # in this order
    ("percentiles", "Under full load: how late is the interactive program?"),
    ("cdf", "The same, all frames"),
    ("timeline", "Switching the optimizer on and off during a run"),
    ("scenarios", "Other kinds of background load"),
    ("parts", "Which part of the optimizer helps, and what does it cost?"),
)
WIDTH = 900


def headline(folder):
    """The sentence about the scenario 'loaded' in tables.md, if there is one."""
    tables = (folder / "tables.md").read_text().splitlines()
    return next((line for line in tables if line.startswith("p99 lateness went from")), "")


class BenchView(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._folders = QComboBox()
        self._folders.activated.connect(lambda i: self.load(self._folders.itemData(i)))
        browse = QPushButton("Open folder ...")
        browse.clicked.connect(self._browse)
        row = QHBoxLayout()
        row.addWidget(QLabel("Results"))
        row.addWidget(self._folders, 1)
        row.addWidget(browse)

        self._page = QScrollArea(widgetResizable=True)
        layout = QVBoxLayout(self)
        layout.addLayout(row)
        layout.addWidget(self._page)

        self._folder = None  # what the user wants to see
        self._drawing = None  # what bench/plot.py works on
        self._plot = QProcess(self)
        self._plot.finished.connect(self._drawn)

    def showEvent(self, event):
        """The tab has been opened: show the official results first."""
        super().showEvent(event)
        self.list_folders()
        if self._folder is None and self._folders.count() > 0:
            self.load(self._folders.currentData())

    def list_folders(self):
        """All benchmarks in bench/results/, the official one first and then the newest."""
        found = sorted((path.parent for path in RESULTS.glob("*/summary.json")),
                       key=lambda path: (path.name == "final", path.stat().st_mtime), reverse=True)
        current = self._folders.currentData()
        self._folders.clear()
        for folder in found:
            self._folders.addItem(folder.name, folder)
        if current in found:
            self._folders.setCurrentIndex(found.index(current))

    def _browse(self):
        chosen = QFileDialog.getExistingDirectory(self, "Results of a benchmark", str(RESULTS))
        if chosen:
            self._folders.addItem(chosen, Path(chosen))
            self._folders.setCurrentIndex(self._folders.count() - 1)
            self.load(Path(chosen))

    def load(self, folder):
        self._folder = folder
        if not (folder / "summary.json").exists():
            self._show([QLabel(f"{folder} contains no results of bench/run_bench.py.")])
        elif (folder / "tables.md").exists():
            self._show_figures()
        else:
            self._show([QLabel("Drawing the figures ...")])
            if self._plot.state() == QProcess.ProcessState.NotRunning:
                self._drawing = folder
                self._plot.start(sys.executable, [str(ROOT / "bench" / "plot.py"), str(folder)])

    def _drawn(self, *_):
        error = bytes(self._plot.readAllStandardError()).decode(errors="replace")
        if self._drawing == self._folder and not (self._folder / "tables.md").exists():
            self._show([QLabel("bench/plot.py has failed:\n" + error[-600:])])
        else:
            self.load(self._folder)  # perhaps another one than at the start

    def _show_figures(self):
        parts = [QLabel(headline(self._folder))]
        parts[0].setProperty("big", True)
        for name, title in FIGURES:
            picture = QPixmap(str(self._folder / "figures" / f"{name}.png"))
            if picture.isNull():
                continue
            image = QLabel()
            image.setPixmap(picture.scaledToWidth(WIDTH, Qt.TransformationMode.SmoothTransformation))
            heading = QLabel(title)
            heading.setProperty("big", True)
            parts += [heading, image]
        if len(parts) == 1:
            parts.append(QLabel("These results contain nothing to compare; see tables.md."))
        self._show(parts)

    def _show(self, parts):
        page = QWidget()
        page.setStyleSheet("background: white;")
        layout = QVBoxLayout(page)
        for part in parts:
            part.setWordWrap(True)
            layout.addWidget(part)
        layout.addStretch()
        self._page.setWidget(page)
