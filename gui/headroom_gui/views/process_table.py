"""The live process table."""

from PyQt6.QtCore import QSize, Qt, pyqtSignal
from PyQt6.QtWidgets import (QAbstractItemView, QCheckBox, QHBoxLayout, QHeaderView, QLineEdit, QMenu,
                             QTableView, QVBoxLayout, QWidget)

from ..models import CPU, NAME, WIDTHS, ProcessFilter, ProcessModel


class ProcessTable(QWidget):
    foreground_chosen = pyqtSignal(int)  # the user wants this PID to be the foreground app
    foreground_released = pyqtSignal()  # follow the active window again

    def __init__(self, parent=None):
        super().__init__(parent)
        self._model = ProcessModel(self)
        self._filter = ProcessFilter(self)
        self._filter.setSourceModel(self._model)

        self._text = QLineEdit(placeholderText="Filter by name, class or PID", clearButtonEnabled=True)
        self._with_idle = QCheckBox("Show idle processes")
        self._text.textChanged.connect(self._filter_changed)
        self._with_idle.toggled.connect(self._filter_changed)

        self._view = view = QTableView(sortingEnabled=True, showGrid=False, wordWrap=False)
        view.setModel(self._filter)
        view.sortByColumn(CPU, Qt.SortOrder.DescendingOrder)
        view.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        view.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        view.verticalHeader().hide()
        view.verticalHeader().setDefaultSectionSize(22)
        view.setIconSize(QSize(10, 10))
        view.horizontalHeader().setSectionResizeMode(NAME, QHeaderView.ResizeMode.Stretch)
        for column, width in enumerate(WIDTHS):
            if column != NAME:
                view.setColumnWidth(column, width)
        view.setContextMenuPolicy(Qt.ContextMenuPolicy.CustomContextMenu)
        view.customContextMenuRequested.connect(self._show_menu)

        row = QHBoxLayout()
        row.addWidget(self._text, 1)
        row.addWidget(self._with_idle)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.addLayout(row)
        layout.addWidget(view)

    def show_processes(self, processes):
        self._model.update(processes)

    def _filter_changed(self):
        self._filter.show_only(self._text.text(), self._with_idle.isChecked())

    def menu_for(self, index):
        """The menu for a row of the table."""
        process = self._model.process(self._filter.mapToSource(index).row())
        menu = QMenu(self)
        name, pid = process["comm"], process["pid"]
        menu.addAction(f"Mark {name} ({pid}) as the foreground app",
                       lambda: self.foreground_chosen.emit(pid))
        menu.addAction("Follow the active window", self.foreground_released.emit)
        return menu

    def _show_menu(self, position):
        index = self._view.indexAt(position)
        if index.isValid():
            self.menu_for(index).popup(self._view.viewport().mapToGlobal(position))
