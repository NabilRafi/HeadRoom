"""The process table as a Qt model: what each column shows, and how rows are filtered and sorted."""

from PyQt6.QtCore import QAbstractTableModel, QModelIndex, QSortFilterProxyModel, Qt
from PyQt6.QtGui import QColor, QFont

from . import style

RAW = Qt.ItemDataRole.UserRole  # the value behind the text, for sorting

ACTIONS = {"boost": "boosted", "demote": "demoted", "": ""}


def class_of(process):
    return "" if process["cls"] == "UNKNOWN" else process["cls"]


# title, value, text, explanation
COLUMNS = (
    ("PID", lambda p: p["pid"], str, "Process ID"),
    ("Name", lambda p: p["comm"], str, "Name of the program"),
    ("Class", class_of, str, "What headroomd takes the process for"),
    ("CPU", lambda p: p["cpu"], "{:.0f}%".format, "CPU time it got, in % of one CPU"),
    ("Burst", lambda p: p["tau_ms"], "{:.1f} ms".format,
     "Predicted length of its next CPU burst: the exponential average of the past ones,\n"
     "tau(n+1) = a * t(n) + (1 - a) * tau(n), as in shortest-job-first scheduling"),
    ("Nice", lambda p: p["nice"], str, "-20: much weight, gets more CPU time; 19: little weight"),
    ("Policy", lambda p: p["policy"], str, "Scheduling policy: OTHER is the normal one"),
    ("Core", lambda p: p["cpu_last"], str, "The CPU it ran on last"),
    ("Headroom", lambda p: ACTIONS[p["act"]], str, "What headroomd has done with its priority"),
)
NAME, CLASS, CPU = 1, 2, 3
WIDTHS = (62, 0, 124, 56, 78, 48, 70, 48, 84)  # in pixels; the name gets the rest


class ProcessModel(QAbstractTableModel):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._pids = []  # the process in each row
        self._processes = {}
        self._bold = QFont()
        self._bold.setBold(True)

    def update(self, processes):
        """Shows new numbers. A process keeps its row, so the selection stays on it."""
        if processes is self._processes:
            return
        for row in reversed(range(len(self._pids))):
            if self._pids[row] not in processes:
                self.beginRemoveRows(QModelIndex(), row, row)
                del self._pids[row]
                self.endRemoveRows()
        self._processes = processes
        if self._pids:
            last = self.index(len(self._pids) - 1, len(COLUMNS) - 1)
            self.dataChanged.emit(self.index(0, 0), last)
        new = sorted(processes.keys() - set(self._pids))
        if new:
            first = len(self._pids)
            self.beginInsertRows(QModelIndex(), first, first + len(new) - 1)
            self._pids += new
            self.endInsertRows()

    def process(self, row):
        return self._processes[self._pids[row]]

    def rowCount(self, parent=QModelIndex()):
        return 0 if parent.isValid() else len(self._pids)

    def columnCount(self, parent=QModelIndex()):
        return 0 if parent.isValid() else len(COLUMNS)

    def headerData(self, section, orientation, role=Qt.ItemDataRole.DisplayRole):
        if orientation != Qt.Orientation.Horizontal:
            return None
        title, _, _, explanation = COLUMNS[section]
        return {Qt.ItemDataRole.DisplayRole: title,
                Qt.ItemDataRole.ToolTipRole: explanation}.get(role)

    def data(self, index, role=Qt.ItemDataRole.DisplayRole):
        process = self.process(index.row())
        _, value, text, _ = COLUMNS[index.column()]
        if role == Qt.ItemDataRole.DisplayRole:
            return text(value(process))
        if role == RAW:
            return value(process)
        if role == Qt.ItemDataRole.DecorationRole and index.column() == CLASS:
            return QColor(style.CLASSES.get(process["cls"], style.SURFACE))
        if role == Qt.ItemDataRole.TextAlignmentRole and not isinstance(value(process), str):
            return Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter
        if role == Qt.ItemDataRole.FontRole and process["fg"]:
            return self._bold  # the foreground app stands out
        return None


class ProcessFilter(QSortFilterProxyModel):
    """Sorts by the numbers and not by their text, and hides idle processes."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setSortRole(RAW)
        self._text = ""
        self._with_idle = False

    def show_only(self, text, with_idle):
        """Rows with this text in the name, the class or the PID."""
        self._text, self._with_idle = text.lower(), with_idle
        self.invalidateFilter()

    def filterAcceptsRow(self, row, parent):
        process = self.sourceModel().process(row)
        if not (self._with_idle or process["fg"] or process["cls"] not in ("IDLE", "UNKNOWN")):
            return False
        return self._text in f"{process['comm']} {class_of(process)} {process['pid']}".lower()
