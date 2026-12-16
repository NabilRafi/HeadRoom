"""headroomd --dry-run with real processes: does it recognise them, and does it leave them alone?

Run `make` first, then `.venv/bin/pytest`. Needs Linux, but no root. HR_LIVE_SECONDS=60 makes the
main test as long as the acceptance criterion of Phase 3 asks for.
"""

import json
import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="needs /proc")

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
SECONDS = float(os.environ.get("HR_LIVE_SECONDS", "6"))
CHANGE = re.compile(r"headroomd: ([\d.]+) s: pid (\d+) \((.*)\) (\w+) -> (\w+): ")


@pytest.fixture
def start():
    """Starts programs of this project and ends them after the test."""
    started = []

    def run(program, *args, **options):
        started.append(subprocess.Popen([str(BUILD / program), *map(str, args)], text=True,
                                        **options))
        return started[-1]

    yield run
    for process in started:
        if process.poll() is None:
            process.terminate()
        process.communicate()


def children(pid):
    out = subprocess.run(["ps", "-o", "pid=", "--ppid", str(pid)], capture_output=True, text=True)
    return [int(p) for p in out.stdout.split()]


def start_load(start, *args):
    """Starts stressgen with 2 workers per CPU. Returns the PIDs of the workers."""
    workers = 2 * len(os.sched_getaffinity(0))
    load = start("stressgen", "--workers", workers, "--duration", 0, *args,
                 stdout=subprocess.DEVNULL)
    while len(children(load.pid)) < workers:
        time.sleep(0.02)
    return children(load.pid)


def settings(pids):
    """nice, policy and allowed CPUs of these processes."""
    return {pid: (os.getpriority(os.PRIO_PROCESS, pid), os.sched_getscheduler(pid),
                  os.sched_getaffinity(pid)) for pid in pids}


def changes_of(daemon):
    """Ends the daemon and returns {pid: [(time, class before, class after), ...]}."""
    daemon.send_signal(signal.SIGTERM)
    _, log = daemon.communicate(timeout=5)
    assert daemon.returncode == 0, log
    result = {}
    for at, pid, _, before, after in CHANGE.findall(log):
        result.setdefault(int(pid), []).append((float(at), before, after))
    return result


def test_load_is_batch_and_probe_is_interactive(start):
    workers = start_load(start)
    probe = start("latprobe", "--duration", 3600, stdout=subprocess.DEVNULL)
    before = settings(workers + [probe.pid])
    daemon = start("headroomd", "--dry-run", "--verbose", stderr=subprocess.PIPE)
    time.sleep(SECONDS)
    assert settings(workers + [probe.pid]) == before  # a dry run changes nothing
    changes = changes_of(daemon)
    for pid, expected in [(w, "BATCH") for w in workers] + [(probe.pid, "INTERACTIVE")]:
        # One label within 2 seconds, and no other one after that.
        assert [(c[1], c[2]) for c in changes.get(pid, [])] == [("UNKNOWN", expected)], pid
        assert changes[pid][0][0] <= 2.0


def test_new_load_is_recognised_at_once(start):
    daemon = start("headroomd", "--dry-run", "--verbose", stderr=subprocess.PIPE)
    time.sleep(1.5)
    workers = start_load(start)
    born = time.monotonic()
    time.sleep(2)
    elapsed = time.monotonic() - born
    changes = changes_of(daemon)
    for pid in workers:
        assert changes[pid][0][1:] == ("UNKNOWN", "BATCH")
    # The daemon started about 1.5 s before the workers, so the times are comparable.
    assert max(changes[pid][0][0] for pid in workers) < 1.5 + elapsed


def test_disk_io_is_not_batch(start, tmp_path):
    workers = start_load(start, "--kind", "mixed", "--io-dir", "/var/tmp")
    time.sleep(3)
    done = subprocess.run([BUILD / "headroomd", "--dump", "--json", "--period-ms", "1000"],
                          check=True, capture_output=True, text=True)
    procs = {p["pid"]: p for p in json.loads(done.stdout)["procs"]}
    kinds = {pid: Path(f"/proc/{pid}/cmdline").read_text().split("\0")[2] for pid in workers}
    for pid, kind in kinds.items():
        assert (procs[pid]["cls"] == "BATCH") == (kind == "cpu"), procs[pid]


def test_foreground_option(start):
    workers = start_load(start)
    done = subprocess.run([BUILD / "headroomd", "--dump", "--json", "--fg", str(workers[0])],
                          check=True, capture_output=True, text=True)
    procs = {p["pid"]: p for p in json.loads(done.stdout)["procs"]}
    assert (procs[workers[0]]["cls"], procs[workers[0]]["fg"]) == ("INTERACTIVE", True)
    assert (procs[workers[1]]["cls"], procs[workers[1]]["fg"]) == ("BATCH", False)
    assert procs[os.getppid()]["denied"]  # what started the daemon is protected


@pytest.mark.parametrize("name", ["SIGINT", "SIGQUIT", "SIGTERM", "SIGHUP"])
def test_cleans_up_on_signals(start, name):
    daemon = start("headroomd", "--dry-run", stderr=subprocess.PIPE)
    daemon.stderr.readline()  # it says hello
    daemon.send_signal(signal.Signals[name])
    _, log = daemon.communicate(timeout=5)
    assert daemon.returncode == 0 and "ran for" in log


def test_goes_on_if_nobody_reads_the_log(start):
    read_end, write_end = os.pipe()
    daemon = start("headroomd", "--dry-run", "--verbose", stderr=write_end)
    os.close(write_end)
    os.close(read_end)
    start_load(start)  # gives it something to write
    time.sleep(1.5)
    assert daemon.poll() is None
    daemon.terminate()
    assert daemon.wait(timeout=5) == 0
