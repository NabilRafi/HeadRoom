"""Live measurements: the latency probe, a background load, and a demo that uses both.

The GUI measures nothing itself. Every number comes from build/latprobe, which also writes it to a
CSV file in bench/results/live-<date>-<time>/. The probe and the load are children of the GUI, so
they share one session and one CPU cgroup (docs/BENCHMARKING.md).
"""

import json
import os
import sys
import time
from datetime import datetime
from pathlib import Path

import numpy as np
from PyQt6.QtCore import QObject, QProcess, QThreadPool, QTimer, pyqtSignal

ROOT = Path(__file__).resolve().parents[2]
RESULTS = ROOT / "bench" / "results"

PROBE = {"period_us": 5000, "work_us": 500}  # as in bench/scenarios.yaml
WARMUP_S, PHASE_S = 3, 20  # demo: let the load start up, then this long without and with Headroom
LONGEST_S = 3600  # a probe that nobody stops ends after an hour


def p99(values):
    """Nearest rank, as in tools/latprobe.c."""
    ordered = np.sort(values)
    return float(ordered[min(int(0.99 * len(ordered)), len(ordered) - 1)])


class Tool(QObject):
    """One of the programs in build/, running in the background."""
    running_changed = pyqtSignal(bool)
    failed = pyqtSignal(str)

    def __init__(self, parent=None):
        super().__init__(parent)
        self._process = QProcess(self)
        self._process.stateChanged.connect(self._state_changed)
        self._process.errorOccurred.connect(self._error)

    @property
    def running(self):
        return self._process.state() != QProcess.ProcessState.NotRunning

    @property
    def pid(self):
        return self._process.processId()

    def _start(self, name, *args):
        self._process.start(str(ROOT / "build" / name), [str(arg) for arg in args])

    def stop(self, wait=False):
        """The program writes its results, then it ends and running_changed(False) is sent."""
        if self.running:
            self._process.terminate()
            if wait:
                self._process.waitForFinished(5000)

    def _state_changed(self, state):
        if state != QProcess.ProcessState.Starting:
            self.running_changed.emit(state == QProcess.ProcessState.Running)

    def _error(self, error):
        if error == QProcess.ProcessError.FailedToStart:
            self.failed.emit(f"{self._process.program()} is missing: run make first")


class Load(Tool):
    """stressgen: CPU-bound processes, two for each CPU."""

    def start(self):
        self._start("stressgen", "--workers", 2 * len(os.sched_getaffinity(0)), "--duration", 0)


class Probe(Tool):
    """latprobe: an interactive program that wants to draw a frame every 5 ms."""
    frames = pyqtSignal(object)  # a numpy array, one row per frame: time, lateness, wait, response

    def __init__(self, parent=None):
        super().__init__(parent)
        self._process.readyReadStandardOutput.connect(self._read)

    def start(self, csv_path):
        csv_path.parent.mkdir(parents=True, exist_ok=True)
        self._start("latprobe", "--period-us", PROBE["period_us"], "--work-us", PROBE["work_us"],
                    "--duration", LONGEST_S, "--live", "--out", csv_path)

    def _read(self):
        lines = []
        while self._process.canReadLine():
            lines.append(bytes(self._process.readLine()).split(b","))
        if lines:
            self.frames.emit(np.array(lines, dtype=float))


def new_folder():
    return RESULTS / datetime.now().strftime("live-%Y%m%d-%H%M%S")


class Demo(QObject):
    """The live demo: full load, first without Headroom and then with it."""
    said = pyqtSignal(str)  # what is going on, for the user
    phase_changed = pyqtSignal(str, float)  # warmup, off, on, done or stopped, and its length in s
    ended = pyqtSignal()

    def __init__(self, client, load, probe, parent=None):
        super().__init__(parent)
        self._client, self._load, self._probe = client, load, probe
        for tool in (load, probe):
            tool.running_changed.connect(self._tool_changed)
        self._timer = QTimer(self, singleShot=True)
        self._timer.timeout.connect(self._next_phase)
        self.running = False  # until the result is there
        self.result = None  # numbers() of the last complete demo

    def start(self):
        self._csv = new_folder() / "loaded" / "switching-1.csv"
        self._switches = []  # when the optimizer was switched off and on
        self._complete = False
        self.running = True
        self.result = None
        self._client.send("disable")
        self._load.start()
        self._probe.start(self._csv)
        self.said.emit("Demo: starting the background load ...")
        self.phase_changed.emit("warmup", WARMUP_S)
        self._timer.start(int(WARMUP_S * 1000))

    def _next_phase(self):
        if len(self._switches) == 2:
            self._complete = True
            self.stop()
            return
        on = len(self._switches) == 1
        self._switches.append({"t": time.monotonic(), "on": on})
        self._client.send("enable" if on else "disable")
        self.said.emit(f"Demo: {PHASE_S} s {'with Headroom' if on else 'of Linux as it is'} ...")
        self.phase_changed.emit("on" if on else "off", PHASE_S)
        self._timer.start(int(PHASE_S * 1000))

    def stop(self):
        """The time is over, the user has had enough, or something has gone wrong."""
        if not self.running:
            return
        self._timer.stop()
        self._load.stop()
        if self._probe.running:
            self._probe.stop()  # it writes its file first; then _tool_changed() brings us back here
        else:
            self.running = False
            self._report()

    def _tool_changed(self, running):
        if not running:
            self.stop()

    def _report(self):
        """The result, from the CSV file that the probe has written."""
        if self._complete:
            csv_path, switches = self._csv, self._switches
            self.result = numbers(csv_path, switches)
            self.said.emit(sentence(self.result))
            self.phase_changed.emit("done", 0)
            # Looking up the description of the machine takes a while, so not in this thread.
            QThreadPool.globalInstance().start(lambda: save_summary(csv_path, switches))
        else:
            self.said.emit("Demo stopped.")
            self.phase_changed.emit("stopped", 0)
        self.ended.emit()


def numbers(csv_path, switches):
    """The p99 in ms without and with Headroom, and the change in %, from the probe's CSV file."""
    frames = np.loadtxt(csv_path, delimiter=",", skiprows=1)
    start = [phase["t"] for phase in switches] + [switches[-1]["t"] + PHASE_S]
    result = {"csv": str(csv_path.relative_to(RESULTS.parents[1]))}
    for column, key in ((1, "lateness_ms"), (2, "wait_ms")):
        off, on = (p99(frames[(frames[:, 0] >= start[i]) & (frames[:, 0] < start[i + 1]), column])
                   / 1000 for i in range(2))
        result[key] = {"off": off, "on": on, "change_pct": 100 * (on / off - 1) if off else None}
    return result


def sentence(result):
    """One line of text: the p99 without and with Headroom."""
    parts = []
    for key, name in (("lateness_ms", "p99 lateness"), ("wait_ms", "p99 wait for a CPU")):
        off, on, change = result[key]["off"], result[key]["on"], result[key]["change_pct"]
        parts.append(f"{name} {off:.1f} \N{RIGHTWARDS ARROW} {on:.1f} ms"
                     + ("" if change is None else f" ({change:+.0f}%)"))
    return f"Demo: {', '.join(parts)}. All frames: {result['csv']}"


def compare(csv_path, switches):
    """One line of text: the p99 without and with Headroom."""
    return sentence(numbers(csv_path, switches))


def save_summary(csv_path, switches):
    """Writes the same files as bench/run_bench.py, so that bench/plot.py can draw the run."""
    sys.path.insert(0, str(ROOT / "bench"))
    import run_bench
    folder = csv_path.parents[1]
    run = {"switches": switches, "csv": str(csv_path.relative_to(folder))}
    summary = {"duration_s": 2 * PHASE_S, "warmup_s": 0, "probe": PROBE,
               "scenarios": {"loaded": {"switching": {"median": {}, "min": {}, "max": {},
                                                      "runs": [run]}}}}
    (folder / "summary.json").write_text(json.dumps(summary, indent=1) + "\n")
    (folder / "env.json").write_text(
        json.dumps(run_bench.describe_machine(os.environ.get("HR_BENCH_HOST")), indent=1) + "\n")
