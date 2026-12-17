"""The GUI without a screen: its parts, and the whole window together with the real headroomd.

Run `make` first, then `.venv/bin/pytest`. Needs Linux and PyQt6, but no root and no desktop: Qt draws
into memory, and headroomd runs in user mode.
"""

import csv
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "gui"))
os.environ["QT_QPA_PLATFORM"] = "offscreen"

np = pytest.importorskip("numpy")
pytest.importorskip("pyqtgraph")
pytest.importorskip("PyQt6")
from PyQt6.QtCore import Qt  # noqa: E402
from PyQt6.QtTest import QAbstractItemModelTester, QTest  # noqa: E402
from PyQt6.QtWidgets import QApplication, QLabel  # noqa: E402

from headroom_gui import app, live  # noqa: E402
from headroom_gui.daemon_client import DaemonClient  # noqa: E402
from headroom_gui.models import COLUMNS, ProcessFilter, ProcessModel  # noqa: E402
from headroom_gui.views import bench_view  # noqa: E402
from headroom_gui.views.latency_plot import LatencyPlot  # noqa: E402

needs_daemon = pytest.mark.skipif(
    not sys.platform.startswith("linux") or Path("/sys/fs/cgroup/headroom").exists(),
    reason="needs /proc, and no headroomd at work")


@pytest.fixture(autouse=True)
def qt(monkeypatch):
    """Qt calls our functions, so their exceptions do not reach pytest by themselves."""
    errors = []
    monkeypatch.setattr(sys, "excepthook", lambda *error: errors.append(error[1]))
    monkeypatch.delenv("DISPLAY", raising=False)  # do not follow the windows of a real desktop
    yield QApplication.instance() or QApplication(["test"])
    assert errors == []


def wait_until(condition, seconds=10):
    end = time.monotonic() + seconds
    while not condition():
        assert time.monotonic() < end, "this takes too long"
        QTest.qWait(10)


def recorded(signal_):
    """A list to which every value of the signal will be added."""
    values = []
    signal_.connect(lambda *value: values.append(value[0] if value else None))
    return values


# ---- the parts ----


def line(*processes, full=True, **settings):
    """What headroomd writes about one sample."""
    result = {"t": 1.0, "mode": "user", "enabled": False, "dry_run": False, "period_ms": 200,
              "fg_pid": 0, "overhead_pct": None, "changes": 0, "full": full, "procs": list(processes)}
    if full:
        result |= {"psi_cpu_avg10": 12.5, "cpus": [10.0, 90.0]}
    return result | settings


def process(pid, comm="cat", cls="INTERACTIVE", **more):
    return {"pid": pid, "comm": comm, "cls": cls, "fg": False, "cpu": 0.0, "tau_ms": 1.0, "nice": 0,
            "policy": "OTHER", "cpu_last": 0, "act": ""} | more


def test_client_takes_over_numbers_and_settings():
    client = DaemonClient()
    updates, active, running = map(recorded, (client.updated, client.active_changed,
                                              client.running_changed))
    client.digest(line(process(1), process(2)))
    assert (len(updates), active, running) == (1, [], [True])
    assert client.processes.keys() == {1, 2}
    assert (client.cpus, client.cpu_pressure) == ([10.0, 90.0], 12.5)

    client.digest(line(process(1, cpu=50.0), full=False))  # a sample in between: no hurry
    assert len(updates) == 1 and client.processes.keys() == {1, 2}
    client.digest(line(full=False, enabled=True))  # but a command that was obeyed is shown at once
    assert (len(updates), active) == (2, [True])
    client.digest(line(full=False, enabled=True, dry_run=True))
    assert (len(updates), active) == (3, [True, False])  # a dry run changes nothing
    client.digest(line(process(2)))
    assert client.processes.keys() == {2}


def shown(table, column=1):
    return [table.index(row, column).data() for row in range(table.rowCount())]


def test_table_sorts_numbers_and_hides_idle_processes():
    model, table = ProcessModel(), ProcessFilter()
    table.setSourceModel(model)
    testers = [QAbstractItemModelTester(m, QAbstractItemModelTester.FailureReportingMode.Fatal)
               for m in (model, table)]  # they check that rows come and go by Qt's rules
    table.sort(3, Qt.SortOrder.DescendingOrder)
    model.update({9: process(9, "nine", cpu=9.0), 10: process(10, "ten", "BATCH", cpu=100.0),
                  11: process(11, "idle", "IDLE"), 12: process(12, "new", "UNKNOWN"),
                  13: process(13, "front", "IDLE", fg=True)})
    assert shown(table) == ["ten", "nine", "front"]  # by the number: "9%" is not above "100%"
    assert shown(table, 3) == ["100%", "9%", "0%"]

    model.update({9: process(9, "nine", cpu=200.0), 10: process(10, "ten", "BATCH", cpu=100.0),
                  14: process(14, "last", act="boost", nice=-5)})
    assert shown(table) == ["nine", "ten", "last"]
    assert [table.index(2, column).data() for column in range(len(COLUMNS))] == [
        "14", "last", "INTERACTIVE", "0%", "1.0 ms", "-5", "OTHER", "0", "boosted"]
    table.show_only("BAT", with_idle=False)
    assert shown(table) == ["ten"]
    table.show_only("14", with_idle=False)
    assert shown(table) == ["last"]
    model.update({11: process(11, "idle", "IDLE")})
    assert shown(table) == []
    table.show_only("", with_idle=True)
    assert shown(table) == ["idle"]
    del testers


class Desktop:
    """Stands in for fg_detect.ActiveWindow."""

    def __init__(self):
        self.active = 100
        self.news, self.x_server = os.pipe()

    def fileno(self):
        return self.news

    def pid(self):
        return self.active

    def wait_for_change(self, timeout):
        return bool(os.read(self.news, 1))

    def click(self, pid):
        self.active = pid
        os.write(self.x_server, b"x")


def test_foreground_is_the_active_window_or_the_marked_app(monkeypatch):
    desktop = Desktop()
    monkeypatch.setattr(app, "ActiveWindow", lambda: desktop)
    foreground = app.Foreground()
    assert foreground.pid == 100
    changes = recorded(foreground.changed)
    for window in (200, os.getpid(), None, 300):  # ours does not count, and not every one has a PID
        desktop.click(window)
        QTest.qWait(30)
    assert changes == [200, 300]
    foreground.mark(42)
    desktop.click(400)
    QTest.qWait(30)
    assert foreground.pid == 42
    foreground.mark(None)
    assert foreground.pid == 400


def test_graph_shows_the_rolling_p99_and_who_was_in_charge():
    plot = LatencyPlot()
    plot.restart()
    plot._start -= 10  # the probe has been running for 10 s
    late = np.arange(1000.0)
    plot.add_frames(np.stack([np.linspace(5, 10, 1000), late, late / 2, late], axis=1))
    (now, wait, lateness, on), = [(p[0], p[2], p[1], p[3]) for p in plot._points]
    assert 10 <= now < 11 and not on
    last_2_s = late[-400:]
    assert lateness == pytest.approx(np.sort(last_2_s)[int(0.99 * 400)] / 1000, abs=0.002)
    assert wait == pytest.approx(lateness / 2)

    for now, active, lateness in ((11, True, 4000), (12, True, 4000), (13, False, 90000)):
        plot._start -= 1
        plot.set_active(active)
        plot.add_frames(np.array([[now, lateness, 2000, 0]]))
    (start, end), = plot._periods
    assert 11 <= start < 12 and 13 <= end < 14
    for graph in plot._graphs:
        assert len(graph._shades) == 1
        on, off = (np.isfinite(graph._lines[state].getData()[1]).tolist() for state in (True, False))
        # Each line goes on to the first point after a switch, so there is no gap.
        assert (on, off) == ([False, True, True, True], [True, True, False, True])
    assert plot._graphs[1].viewRange()[1] == [0, 100]  # 90 ms fit in
    plot.restart()
    assert not plot._points and not plot._periods and not plot._graphs[0]._shades


# ---- the whole window ----


@pytest.fixture
def window(tmp_path, monkeypatch):
    results = tmp_path / "bench" / "results"
    for module in (live, bench_view):
        monkeypatch.setattr(module, "RESULTS", results)
    window = app.MainWindow(as_root=False)
    window.show()
    wait_until(lambda: window.client.running)
    yield window
    window.close()
    for process_ in (window.client._process, window.load._process, window.probe._process):
        assert process_.state() == process_.ProcessState.NotRunning


def status(window, key):
    return window.client.status[key]


@needs_daemon
def test_window_controls_the_daemon(window):
    assert (status(window, "enabled"), status(window, "changes")) == (False, 0)  # first look
    assert window.optimizer.text() == "Optimizer OFF" and window.start_button.isHidden()
    assert window.table._model.rowCount() > 10
    for click, key, value in ((window.optimizer.click, "enabled", True),
                              (window.dry_run.click, "dry_run", True),
                              (lambda: window.period.setValue(4), "period_ms", 1000),
                              (lambda: window.period.setValue(0), "period_ms", 50)):
        click()
        wait_until(lambda: status(window, key) == value)
    assert window.optimizer.text() == "Optimizer ON" and window.dry_run.isChecked()
    window.optimizer.click()
    wait_until(lambda: window.optimizer.text() == "Optimizer OFF")


@needs_daemon
def test_user_marks_the_foreground_app(window):
    with subprocess.Popen(["sleep", "60"]) as sleeper:
        window.table._with_idle.click()
        window.table._text.setText(str(sleeper.pid))
        wait_until(lambda: window.table._filter.rowCount() == 1)
        menu = window.table.menu_for(window.table._filter.index(0, 0))
        mark, follow = menu.actions()
        mark.trigger()
        wait_until(lambda: status(window, "fg_pid") == sleeper.pid)
        wait_until(lambda: f"sleep ({sleeper.pid})" in window.foreground_text.text())
        follow.trigger()
        wait_until(lambda: status(window, "fg_pid") == 0)
        sleeper.kill()


@needs_daemon
def test_daemon_can_be_started_again(window):
    window.optimizer.click()
    wait_until(lambda: window.client.active)
    os.kill(window.client._process.processId(), signal.SIGKILL)
    wait_until(lambda: not window.client.running)
    assert not window.start_button.isHidden() and window.optimizer.isHidden()
    assert not window.demo_button.isEnabled() and window.table._model.rowCount() == 0
    window.start_button.click()
    wait_until(lambda: window.client.running)
    assert not status(window, "enabled") and window.start_button.isHidden()


@needs_daemon
def test_probe_started_by_hand(window):
    window.probe_button.click()
    wait_until(lambda: window.plot._points)
    wait_until(lambda: status(window, "fg_pid") == window.probe.pid)
    assert window.probe_button.text() == "Stop latency probe"
    window.probe_button.click()
    wait_until(lambda: not window.probe.running)
    wait_until(lambda: status(window, "fg_pid") == 0)
    (frames,) = live.RESULTS.glob("live-*/probe.csv")
    assert len(frames.read_text().splitlines()) > 20


def p99_of_phases(path, switches, length):
    """Another way to compute what the demo reports."""
    with open(path, newline="") as file:
        rows = [[float(value) for value in row] for row in list(csv.reader(file))[1:]]
    off, on = (switch["t"] for switch in switches)
    for column in (1, 2):
        for start, end in ((off, on), (on, on + length)):
            values = sorted(row[column] for row in rows if start <= row[0] < end)
            yield values[int(0.99 * len(values))] / 1000


@needs_daemon
def test_demo_and_its_figures(window, monkeypatch):
    monkeypatch.setattr(live, "WARMUP_S", 0.5)
    monkeypatch.setattr(live, "PHASE_S", 2)
    monkeypatch.setenv("HR_BENCH_HOST", "test")
    window.dry_run.click()
    wait_until(lambda: status(window, "dry_run"))
    ended = recorded(window.demo.ended)
    window.demo_button.click()
    assert window.demo_button.text() == "Stop the demo" and not window.optimizer.isEnabled()
    wait_until(lambda: len(window.demo._switches) == 1)
    assert window.load.running and window.probe.running and not window.client.active
    wait_until(lambda: len(window.demo._switches) == 2)
    wait_until(lambda: window.client.active)  # and no dry run
    wait_until(lambda: ended)
    switches = window.demo._switches
    assert [switch["on"] for switch in switches] == [False, True]

    (folder,) = live.RESULTS.glob("live-*")
    numbers = list(p99_of_phases(folder / "loaded" / "switching-1.csv", switches, 2))
    text = window.result.text()
    assert "p99 lateness {:.1f} \N{RIGHTWARDS ARROW} {:.1f} ms".format(*numbers[:2]) in text
    assert "p99 wait for a CPU {:.1f} \N{RIGHTWARDS ARROW} {:.1f} ms".format(*numbers[2:]) in text
    assert f"bench/results/{folder.name}/loaded/switching-1.csv" in text
    wait_until(lambda: status(window, "dry_run") and not status(window, "enabled"))  # as before
    assert window.optimizer.isEnabled() and not window.probe.running

    wait_until(lambda: (folder / "env.json").exists(), seconds=30)
    broken = live.RESULTS / "broken"
    broken.mkdir()
    (broken / "summary.json").write_text("{}")
    window.bench.load(broken)  # runs bench/plot.py, which will fail
    window.bench.load(folder)  # but the user has chosen another one before that
    wait_until(lambda: any(not label.pixmap().isNull()
                           for label in window.bench._page.findChildren(QLabel)), seconds=90)
    window.bench.load(broken)
    wait_until(lambda: any("plot.py has failed" in label.text()
                           for label in window.bench._page.findChildren(QLabel)), seconds=60)


@needs_daemon
def test_demo_can_be_stopped(window, monkeypatch):
    monkeypatch.setattr(live, "WARMUP_S", 1)
    window.optimizer.click()
    wait_until(lambda: window.client.active)
    for end in (window.demo_button.click,  # the user, in the warm-up
                lambda: os.kill(window.load.pid, signal.SIGTERM)):  # the load has ended by itself
        window.demo_button.click()
        wait_until(lambda: window.probe.running and window.load.running)
        wait_until(lambda: not window.client.active)
        end()
        wait_until(lambda: not window.demo.running)
        assert window.result.text() == "Demo stopped."
        wait_until(lambda: window.client.active and not window.load.running)  # as it was before
    window.demo_button.click()
    wait_until(lambda: window.probe.running)
    os.kill(window.client._process.processId(), signal.SIGTERM)
    wait_until(lambda: not window.demo.running and not window.load.running)
    assert not window.demo_button.isEnabled()


@needs_daemon
def test_nothing_stays_if_the_gui_is_killed():
    gui = subprocess.Popen([sys.executable, "-m", "headroom_gui", "--user"], cwd=ROOT / "gui",
                           env=os.environ | {"QT_QPA_PLATFORM": "offscreen"})
    children = Path(f"/proc/{gui.pid}/task/{gui.pid}/children")
    try:
        wait_until(lambda: children.read_text().split(), seconds=20)
        (daemon,) = map(int, children.read_text().split())
        QTest.qWait(500)
    finally:
        gui.send_signal(signal.SIGINT)
        gui.wait(timeout=10)
    wait_until(lambda: not Path(f"/proc/{daemon}").exists())
