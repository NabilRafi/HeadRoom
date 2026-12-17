"""The connection to headroomd (docs/ARCHITECTURE.md, section 6).

The GUI starts the daemon itself and holds its three pipes: one line of JSON per sample comes from
stdout, messages come from stderr, and commands go to stdin. If the GUI ends or crashes, the pipes
close. The daemon takes that for "quit" and gives every process its own settings back.

Nothing here waits for anything: Qt calls us when there is something to read.
"""

import json
from pathlib import Path

from PyQt6.QtCore import QObject, QProcess, pyqtSignal

HEADROOMD = Path(__file__).resolve().parents[2] / "build" / "headroomd"
SETTINGS = ("enabled", "dry_run", "period_ms", "fg_pid")  # what commands can change

# How to start the daemon, best way first. Changing priorities freely needs root: sudo works if it does
# not need a password, pkexec shows a window that asks for it. The last one is user mode.
WAYS = (["sudo", "-n"], ["pkexec"], [])


class DaemonClient(QObject):
    updated = pyqtSignal()  # new numbers (once a second), or a command has changed a setting
    active_changed = pyqtSignal(bool)  # the optimizer has been switched on or off
    running_changed = pyqtSignal(bool)
    message = pyqtSignal(str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._process = None
        self._ways = []
        self._forget()

    def _forget(self):
        self.status = {}  # the latest line, without what the next three contain
        self.processes = {}  # PID -> what the daemon says about it
        self.cpus = []  # load of each CPU in %
        self.cpu_pressure = None  # share of the last 10 s in which somebody had to wait for a CPU
        self.active = False  # is the optimizer changing priorities?

    @property
    def running(self):
        """Has the daemon started, and is it still there?"""
        return bool(self.status)

    def _has_process(self):
        return (self._process is not None
                and self._process.state() != QProcess.ProcessState.NotRunning)

    # ---- start and stop ----

    def start(self, as_root=True):
        """Starts the daemon with the optimizer switched off: first look, then switch it on."""
        self._ways = list(WAYS if as_root else WAYS[-1:])
        self._try_next_way()

    def _try_next_way(self):
        command = [*self._ways.pop(0), str(HEADROOMD), "--json", "--disabled"]
        self._daemon_has_spoken = False
        self._process = QProcess(self)
        self._process.readyReadStandardOutput.connect(self._read_lines)
        self._process.readyReadStandardError.connect(self._read_messages)
        self._process.finished.connect(self._ended)
        self._process.errorOccurred.connect(self._failed)
        self._process.start(command[0], command[1:])

    def stop(self):
        """Ends the daemon and waits until it has given all processes their own settings back."""
        self._ways = []
        if self._has_process():
            self.send("quit")
            self._process.closeWriteChannel()
            self._process.waitForFinished(5000)

    def send(self, command):
        """One of the commands in ARCHITECTURE section 6. The answer is in the next line of JSON."""
        if self._has_process():
            self._process.write(f"{command}\n".encode())

    def _failed(self, error):
        if error == QProcess.ProcessError.FailedToStart:  # e.g. there is no pkexec
            self._ended()

    def _ended(self, *_):
        self._read_messages()
        if not self.running and not self._daemon_has_spoken and self._ways:
            self._try_next_way()  # sudo or pkexec has refused
            return
        was_active = self.active
        self._forget()
        if was_active:
            self.active_changed.emit(False)
        self.running_changed.emit(False)
        self.updated.emit()

    # ---- what the daemon says ----

    def _read_lines(self):
        while self._process.canReadLine():
            self.digest(json.loads(bytes(self._process.readLine())))

    def digest(self, line):
        """Takes over what is in a line. Once a second a line contains all processes: that is often
        enough for the table. The ones in between tell quickly that a command has been obeyed."""
        before, self.status = self.status, line
        processes = line.pop("procs")
        if line["full"]:
            self.processes = {process["pid"]: process for process in processes}
            self.cpus, self.cpu_pressure = line.pop("cpus"), line.pop("psi_cpu_avg10")
        active = line["enabled"] and not line["dry_run"]
        if active != self.active:
            self.active = active
            self.active_changed.emit(active)
        if not before:
            self.running_changed.emit(True)
        if line["full"] or any(line[key] != before.get(key) for key in SETTINGS):
            self.updated.emit()

    def _read_messages(self):
        for line in bytes(self._process.readAllStandardError()).decode(errors="replace").splitlines():
            if line.startswith("{"):  # errors are JSON too: {"error": ..., "errno": ..., "pid": ...}
                error = json.loads(line)
                line = error["error"] + (f" (pid {error['pid']})" if error["pid"] else "")
            elif not line.startswith("headroomd: "):
                continue  # sudo or pkexec: there is another way to start
            self._daemon_has_spoken = True
            self.message.emit(line.removeprefix("headroomd: "))
