"""The web bridge (gui/headroom_web): in a process of its own with the real headroomd, and its demo.

Run `make` first, then `.venv/bin/pytest`. Needs Linux and PyQt6, but no root and no desktop: headroomd
runs in user mode, and the bridge writes its live runs into a temporary folder.
"""

import gzip
import http.client
import json
import os
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "gui"))
os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

np = pytest.importorskip("numpy")
pytest.importorskip("PyQt6")
from PyQt6.QtTest import QTest  # noqa: E402
from PyQt6.QtWidgets import QApplication  # noqa: E402

from headroom_gui import live  # noqa: E402
from headroom_web import controller as controller_module  # noqa: E402
from headroom_web.controller import Controller, Refused, RollingP99  # noqa: E402
from headroom_web.hub import QUEUE_EVENTS, Hub  # noqa: E402

needs_daemon = pytest.mark.skipif(
    not sys.platform.startswith("linux") or Path("/sys/fs/cgroup/headroom").exists(),
    reason="needs /proc, and no headroomd at work")


def wait_until(condition, seconds=10):
    end = time.monotonic() + seconds
    while not condition():
        assert time.monotonic() < end, "this takes too long"
        time.sleep(0.05)


# ---- the parts ----


def test_hub_gives_each_page_the_state_and_then_every_event():
    hub = Hub()
    hub.publish("status", {"running": False})
    first, state = hub.listen()
    assert json.loads(state)["status"] == {"running": False}
    hub.publish("latency_point", {"t": 1})
    hub.publish("latency_reset", {"visible_s": 60})
    hub.publish("latency_point", {"t": 2})
    second, state = hub.listen()
    assert json.loads(state)["latency"] == {"visible_s": 60, "points": [{"t": 2}]}
    names = [first.queue.get_nowait()[0] for _ in range(3)]
    assert names == ["latency_point", "latency_reset", "latency_point"] and second.queue.empty()
    for i in range(QUEUE_EVENTS):  # the first page reads nothing more, the second one everything
        hub.publish("message", {"text": str(i)})
        second.queue.get_nowait()
    assert not first.dropped
    hub.publish("message", {"text": "one too many"})
    assert first.dropped and not second.dropped  # the producer has not waited for the first page
    with pytest.raises(ValueError):
        hub.publish("status", {"overhead_pct": float("nan")})  # not JSON


def test_rolling_p99_is_the_one_of_the_window():
    rolling = RollingP99()
    rolling._start -= 10  # the probe has been running for 10 s
    late = np.arange(1000.0)
    point = rolling.add(np.stack([np.linspace(5, 10, 1000), late, late / 2, late], axis=1), on=True)
    assert 10 <= point["t"] < 11 and point["on"]
    assert point["lateness_ms"] == pytest.approx(np.sort(late[-400:])[int(0.99 * 400)] / 1000, abs=0.002)
    assert point["wait_ms"] == pytest.approx(point["lateness_ms"] / 2, abs=0.002)
    assert rolling.add(np.array([[10.1, 5.0, 5.0, 5.0]]), on=True) is None  # too soon for a point


# ---- the bridge with the real daemon ----


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Bridge:
    """python -m headroom_web in a process of its own, and requests to it."""

    def __init__(self, results):
        self.port = free_port()
        env = {key: value for key, value in os.environ.items() if key != "DISPLAY"}
        self.process = subprocess.Popen(
            [sys.executable, "-m", "headroom_web", "--user", "--port", str(self.port),
             "--results", str(results)], cwd=ROOT / "gui", env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        wait_until(lambda: self._up() and self.state()["status"]["running"], seconds=20)

    def _up(self):
        try:
            return self.request("GET", "/api/state")[0] == 200
        except OSError:
            return False

    def request(self, method, path, body=None, headers=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=15)
        sent = {"Content-Type": "application/json"} if body is not None else {}
        connection.request(method, path, json.dumps(body) if body is not None else None,
                           sent | (headers or {}))
        answer = connection.getresponse()
        data = answer.read()
        connection.close()
        return answer.status, data

    def state(self):
        return json.loads(self.request("GET", "/api/state")[1])

    def ask(self, action, body, expect=200):
        code, data = self.request("POST", f"/api/{action}", body)
        assert code == expect, data
        return json.loads(data)

    def children(self):
        path = Path(f"/proc/{self.process.pid}/task/{self.process.pid}/children")
        return [int(pid) for pid in path.read_text().split()]

    def end(self, how=signal.SIGINT):
        self.process.send_signal(how)
        output, _ = self.process.communicate(timeout=20)
        return output


def gone(pids):
    return not any(Path(f"/proc/{pid}").exists() for pid in pids)


@pytest.fixture
def bridge(tmp_path):
    bridge = Bridge(tmp_path / "results")
    yield bridge
    if bridge.process.poll() is None:
        children = bridge.children()
        bridge.end()
        wait_until(lambda: gone(children))


@needs_daemon
def test_page_state_and_requests(bridge):
    code, page = bridge.request("GET", "/basic")
    assert code == 200 and b"EventSource" in page
    state = bridge.state()
    assert state["status"]["mode"] == "user" and not state["status"]["enabled"]
    assert state["tools"] == {"load": False, "probe": False, "probe_pid": None, "demo": False}

    bridge.ask("optimizer", {"on": True})
    bridge.ask("dry-run", {"on": True})
    bridge.ask("period", {"ms": 500})
    wait_until(lambda: (lambda s: s["enabled"] and s["dry_run"] and s["period_ms"] == 500)(
        bridge.state()["status"]))
    assert not bridge.state()["status"]["active"]  # in a dry run nothing is changed

    with subprocess.Popen(["sleep", "30"]) as sleeper:
        bridge.ask("foreground", {"pid": sleeper.pid})
        wait_until(lambda: bridge.state()["status"]["fg_name"] == f"sleep ({sleeper.pid})")
        bridge.ask("foreground", {"pid": None})
        wait_until(lambda: bridge.state()["status"]["fg_pid"] == 0)
        sleeper.kill()

    for action, body in (("period", {"ms": 123}), ("period", {"ms": 500.0}), ("optimizer", {"on": 1}),
                         ("foreground", {"pid": -4}), ("demo", [])):
        assert "error" in bridge.ask(action, body, expect=400)
    assert "error" in bridge.ask("nonsense", {"on": True}, expect=404)
    assert "error" in bridge.ask("daemon", {"on": False}, expect=409)


@needs_daemon
def test_events_probe_and_load(bridge):
    connection = http.client.HTTPConnection("127.0.0.1", bridge.port, timeout=15)
    connection.request("GET", "/api/events")
    events = connection.getresponse()
    assert events.getheader("Content-Type") == "text/event-stream"

    def next_event():
        name = None
        while True:
            line = events.fp.readline().decode()
            if line.startswith("event:"):
                name = line.split(":", 1)[1].strip()
            elif line.startswith("data:") and name:
                return name, json.loads(line.split(":", 1)[1])

    name, snapshot = next_event()
    assert name == "snapshot" and snapshot["status"]["running"]
    bridge.ask("probe", {"on": True})
    bridge.ask("load", {"on": True})
    seen, end = {}, time.monotonic() + 15
    while not {"tools", "latency_reset", "latency_point", "processes", "status"} <= seen.keys():
        assert time.monotonic() < end, f"only {sorted(seen)}"
        name, data = next_event()
        seen[name] = data
    connection.close()
    point = seen["latency_point"]
    assert set(point) == {"t", "lateness_ms", "wait_ms", "on"} and point["wait_ms"] >= 0

    tools = bridge.state()["tools"]
    assert tools["probe"] and tools["load"]
    wait_until(lambda: bridge.state()["status"]["fg_pid"] == tools["probe_pid"])  # the probe is it
    processes = {p["pid"]: p for p in bridge.state()["processes"]["list"]}
    assert {"pid", "comm", "cls", "fg", "cpu", "tau_ms", "nice", "policy", "cpu_last", "act"} <= \
        set(processes[1])
    bridge.ask("probe", {"on": False})
    bridge.ask("load", {"on": False})
    wait_until(lambda: not any(bridge.state()["tools"][key] for key in ("probe", "load")))


@needs_daemon
def test_only_this_computer_and_this_page(bridge, tmp_path):
    folder = tmp_path / "results" / "final"
    (folder / "figures").mkdir(parents=True)
    (folder / "summary.json").write_text('{"scenarios": {}}')
    (folder / "tables.md").write_text("# x\n\np99 lateness went from 2 ms to 1 ms (-50%).\n")
    (folder / "figures" / "cdf.png").write_bytes(b"\x89PNG fake")
    (tmp_path / "secret.json").write_text("{}")

    (result,) = json.loads(bridge.request("GET", "/api/results")[1])
    assert result["official"] and result["headline"].startswith("p99 lateness went from 2 ms")
    assert [figure["url"] for figure in result["figures"]] == ["/api/results/final/figures/cdf.png"]
    assert bridge.request("GET", "/api/results/final/summary.json") == (200, b'{"scenarios": {}}')
    assert bridge.request("GET", result["figures"][0]["url"])[0] == 200
    for path in ("/api/results/../secret.json", "/api/results/final/figures/../summary.json",
                 "/api/results/%2e%2e/secret.json", "/api/results/final/run_bench.log",
                 "/api/results/final/figures/x.png", "/etc/passwd"):
        assert bridge.request("GET", path)[0] == 404, path

    assert bridge.request("GET", "/api/state", headers={"Host": "evil.example"})[0] == 403
    assert bridge.request("GET", "/api/state", headers={"Host": f"localhost:{bridge.port}"})[0] == 200
    origin = {"Origin": "http://evil.example", "Host": f"localhost:{bridge.port}"}
    assert bridge.request("POST", "/api/optimizer", {"on": True}, headers=origin)[0] == 403
    ours = {"Origin": f"http://localhost:{bridge.port}", "Host": f"localhost:{bridge.port}"}
    assert bridge.request("POST", "/api/optimizer", {"on": True}, headers=ours)[0] == 200
    plain = {"Content-Type": "text/plain"}  # what a form of another site can send without asking
    assert bridge.request("POST", "/api/optimizer", {"on": False}, headers=plain)[0] == 415


@needs_daemon
@pytest.mark.parametrize("how", [signal.SIGINT, signal.SIGHUP, signal.SIGKILL])
def test_nothing_stays_when_the_bridge_ends(tmp_path, how):
    bridge = Bridge(tmp_path / "results")
    bridge.ask("load", {"on": True})
    bridge.ask("probe", {"on": True})
    wait_until(lambda: len(bridge.children()) == 3)  # headroomd, stressgen and latprobe
    children = bridge.children()
    output = bridge.end(how)
    if how != signal.SIGKILL:  # Ctrl+C, or the end of the SSH session: it cleans up and says so
        assert bridge.process.returncode == 0, output
    wait_until(lambda: gone(children), seconds=15)


# ---- the demo, through the controller in this process ----


@needs_daemon
def test_demo_through_the_controller(tmp_path, monkeypatch):
    monkeypatch.setattr(live, "RESULTS", tmp_path / "bench" / "results")
    monkeypatch.setattr(live, "WARMUP_S", 0.5)
    monkeypatch.setattr(live, "PHASE_S", 2)
    monkeypatch.setenv("HR_BENCH_HOST", "test")
    monkeypatch.delenv("DISPLAY", raising=False)
    app = QApplication.instance() or QApplication(["test"])
    hub = Hub()
    controller = Controller(hub, as_root=False)
    listener, _ = hub.listen()
    try:
        def wait(condition, seconds=20):
            end = time.monotonic() + seconds
            while not condition():
                assert time.monotonic() < end, "this takes too long"
                QTest.qWait(20)

        def do(action, body):
            future = controller_module.Future()
            controller._do((action, body, future))
            return future.exception()

        wait(lambda: controller.client.running)
        assert do("demo", {"on": True}) is None
        assert isinstance(do("optimizer", {"on": True}), Refused)  # not during the demo
        assert isinstance(do("demo", {"on": True}), Refused)
        wait(lambda: not controller.demo.running and controller.demo.result)
        wait(lambda: not controller.client.status["enabled"])  # as it was before
        events = []
        while not listener.queue.empty():
            name, text = listener.queue.get_nowait()
            events.append((name, json.loads(text)))
        phases = [data["phase"] for name, data in events if name == "demo"]
        assert phases == ["warmup", "off", "on", "done"]
        (done,) = [data for name, data in events if name == "demo" and data["phase"] == "done"]
        result = done["result"]
        assert result == controller.demo.result and not done["running"]
        assert done["text"] == live.sentence(result)
        assert result["lateness_ms"]["off"] > 0 and result["wait_ms"]["on"] >= 0
        assert result["csv"].endswith("loaded/switching-1.csv")
        assert any(name == "latency_point" and data["on"] for name, data in events)
        (folder,) = live.RESULTS.glob("live-*")
        wait(lambda: (folder / "env.json").exists(), seconds=30)  # written in the background
    finally:
        controller.stop()
        app.processEvents()


def fake_recording(folder):
    """A short recording in the format of scripts/record_web_session.py, with values easy to check."""
    def process(pid, cls, cpu, fg=False):
        return {"pid": pid, "comm": f"p{pid}", "cls": cls, "fg": fg, "cpu": cpu, "nice": 0}

    listed = ([process(pid, "IDLE", 0.0) for pid in range(100, 140)]
              + [process(200 + i, "BATCH", 90.0 - i) for i in range(12)]
              + [process(300, "INTERACTIVE", 1.0, fg=True)])
    status = {"running": True, "mode": "full", "enabled": False, "dry_run": False, "active": False,
              "period_ms": 200, "fg_pid": 300, "cpus": [0.5]}
    demo = {"running": True, "phase_s": 4, "text": "", "result": None}
    lines = [[0.0, "snapshot", {"status": status, "processes": {"t": 0, "list": listed}, "messages": []}],
             [4.0, "demo", dict(demo, phase="off")], [8.0, "demo", dict(demo, phase="on")],
             [10.0, "action", {"request": "optimizer", "body": {"on": True}, "answer": 200}]]
    for i in range(1, 100):
        at, on = round(i * 0.2, 3), i >= 50  # the optimizer is on from 10 s
        lines.append([at, "status", dict(status, enabled=on, active=on, cpus=[i / 100])])
        lines.append([at, "latency_point", {"t": at, "lateness_ms": i, "wait_ms": i / 10, "on": on}])
        if i % 5 == 0:
            lines.append([at, "processes", {"t": at, "list": listed}])
    lines.sort(key=lambda line: line[0])

    def stats(scale):
        return {"lateness_us": {"p50": scale, "p95": 2 * scale, "p99": 3 * scale, "max": 9 * scale},
                "runq_us": {"p50": scale, "p95": 2 * scale, "p99": 3 * scale, "max": 9 * scale},
                "missed_pct": 4.0, "cpu_units_per_s": 5 * scale, "workers_demoted": 8,
                "response_us": {"p99": scale}}

    modes = {mode: {"median": stats(10), "min": stats(5), "max": stats(20), "runs": [stats(10)] * 15}
             for mode in ("default", "optimized")}
    summary = {"duration_s": 20, "warmup_s": 5, "probe": {"period_us": 5000},
               "reaction_s": {"median": 0.1, "max": 0.4, "runs": [0.1] * 20},
               "scenarios": {"loaded": modes, "idle": modes}}
    folder.mkdir()
    (folder / "live-20261219-012340").mkdir()
    with gzip.open(folder / "session.jsonl.gz", "wt") as session:
        session.writelines(json.dumps(line) + "\n" for line in lines)
    results = [{"name": "final", "official": True}]
    (folder / "results.json").write_text(json.dumps({"results": results, "summaries": {"final": summary}}))
    return lines, results, summary


def test_preview_leaves_things_out_but_changes_no_value(tmp_path):
    folder = tmp_path / "web-session-20261219-012313"
    lines, results, summary = fake_recording(folder)
    out = tmp_path / "preview_data.js"
    subprocess.run([sys.executable, str(ROOT / "scripts" / "make_web_preview.py"), str(folder), str(out)],
                   check=True, capture_output=True)
    preview = json.loads(out.read_text().split("window.PREVIEW_DATA = ", 1)[1].rstrip().rstrip(";"))
    assert preview["recorded"] == "19 December 2026, 01:23"
    assert folder.name in preview["about"] and "live-20261219-012340" in preview["about"]
    assert preview["results"] == results
    events = preview["events"]
    assert [e for e in events if e[1] in ("latency_point", "demo")] == \
        [e for e in lines if e[1] in ("latency_point", "demo")]
    assert "action" not in {e[1] for e in events}

    statuses = [e for e in events if e[1] == "status"]
    assert all(e in lines for e in statuses)
    kept = [0.0] + [e[0] for e in statuses]
    assert max(b - a for a, b in zip(kept, kept[1:])) <= 4.2  # about one every 4 s
    assert 10.0 in kept  # the optimizer was switched on

    # One process list 8 s into each phase of the demo and 2.5 s after the request; in each the
    # foreground app, the 9 busiest others and the first two idle processes, as they were.
    by_pid = {p["pid"]: p for p in lines[0][2]["processes"]["list"]}
    lists = [e[2]["list"] for e in events if e[1] == "processes"]
    assert [e[0] for e in events if e[1] == "processes"] == [12.0, 13.0, 16.0]
    for listed in lists + [events[0][2]["processes"]["list"]]:
        assert all(p == by_pid[p["pid"]] for p in listed)
        assert [p["pid"] for p in listed] == [100, 101] + list(range(200, 209)) + [300]

    trimmed = preview["summaries"]["final"]
    assert trimmed["reaction_s"] == {"median": 0.1, "max": 0.4}
    loaded, idle = trimmed["scenarios"]["loaded"]["default"], trimmed["scenarios"]["idle"]["optimized"]
    assert set(loaded) == set(idle) == {"median", "min", "max"}
    assert loaded["max"] == {"lateness_us": {"p50": 20, "p95": 40, "p99": 60},
                             "runq_us": {"p50": 20, "p95": 40, "p99": 60}, "missed_pct": 4.0,
                             "cpu_units_per_s": 100, "workers_demoted": 8}
    assert idle["min"] == {"lateness_us": {"p99": 15}, "runq_us": {"p99": 15}, "cpu_units_per_s": 25}
