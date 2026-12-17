"""The load of the CPUs, and how the daemon is doing."""

from PyQt6.QtWidgets import QGridLayout, QLabel, QProgressBar, QWidget

COLUMNS = 4
FACTS = (
    ("pressure", "CPU pressure", "Share of the last 10 s in which some process had to wait for a CPU\n"
                                 "(/proc/pressure/cpu, some avg10)"),
    ("mode", "Mode", "Full mode needs root. In user mode priorities can only be lowered."),
    ("overhead", "headroomd itself uses", "CPU time of all its threads (getrusage)"),
    ("changes", "Priority changes", "System calls that have changed the scheduling of a thread so far"),
)


class SystemPanel(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._layout = QGridLayout(self)
        self._layout.setContentsMargins(0, 0, 0, 0)
        self._bars = []
        self._cpus = None  # what the bars show
        self._facts = {}
        for i, (key, title, explanation) in enumerate(FACTS):
            name, value = QLabel(title), QLabel()
            name.setProperty("soft", True)
            name.setToolTip(explanation)
            self._layout.addWidget(name, 100 + i, 0, 1, 2)  # far below the bars, however many
            self._layout.addWidget(value, 100 + i, 2, 1, 2)
            self._facts[key] = value

    def show_state(self, client):
        while len(self._bars) < len(client.cpus):
            number = len(self._bars)
            bar = QProgressBar(maximum=100, format=f"CPU {number}: %v%")
            self._layout.addWidget(bar, number // COLUMNS, number % COLUMNS)
            self._bars.append(bar)
        if client.cpus is not self._cpus:  # new once a second
            self._cpus = client.cpus
            self.setUpdatesEnabled(False)  # or each bar would repaint itself at once
            for bar, load in zip(self._bars, client.cpus):
                bar.setValue(round(load))
            self.setUpdatesEnabled(True)

        status, pressure = client.status, client.cpu_pressure
        overhead = status.get("overhead_pct")
        self._set("pressure", "" if pressure is None else f"{pressure:.0f}%")
        self._set("mode", {"full": "full (root)", "user": "user (no root)"}.get(status.get("mode"), ""))
        self._set("overhead", "" if overhead is None else f"{overhead:.2f}% of one CPU")
        self._set("changes", str(status.get("changes", "")))

    def _set(self, key, text):
        self._facts[key].setText(text or "\N{EN DASH}")
