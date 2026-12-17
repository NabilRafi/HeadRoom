"""headroomd --json with real processes: what a GUI sees, what it can do, and how it can fail.

Run `make` first, then `.venv/bin/pytest`. Needs Linux, but no root. Without root the daemon can
switch its own processes to SCHED_BATCH and back, which is enough to see whether it obeys.
HR_BUILD=build-tsan tests the daemon that `make tsan` has built (see there).
"""

import array
import fcntl
import json
import os
import pty
import queue
import signal
import subprocess
import sys
import termios
import threading
import time
from pathlib import Path

import pytest

pytestmark = [
    pytest.mark.skipif(not sys.platform.startswith("linux"), reason="needs /proc"),
    pytest.mark.skipif(Path("/sys/fs/cgroup/headroom").exists(), reason="a headroomd is at work"),
]

ROOT = Path(__file__).resolve().parent.parent
HEADROOMD = ROOT / os.environ.get("HR_BUILD", "build") / "headroomd"
STRESSGEN = ROOT / "build" / "stressgen"


class Daemon:
    """headroomd with pipes, as the GUI starts it."""

    def __init__(self, *args, read=True):
        self.process = subprocess.Popen([HEADROOMD, "--json", *args], text=True,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE)
        self.lines = queue.Queue()
        self.errors = []
        self.threads = [threading.Thread(target=self._read_errors)]
        if read:
            self.threads.append(threading.Thread(target=self.read_lines))
        for thread in self.threads:
            thread.start()

    def read_lines(self):
        for line in self.process.stdout:
            self.lines.put(json.loads(line))

    def _read_errors(self):
        self.errors.extend(self.process.stderr)

    def say(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()

    def wait_for(self, condition, seconds=5):
        """The first new line for which the condition holds."""
        end = time.monotonic() + seconds
        while True:
            line = self.lines.get(timeout=max(0.01, end - time.monotonic()))
            if condition(line):
                return line

    def wait(self, seconds=5):
        """Waits for the end. Returns the exit status and what is on stderr."""
        status = self.process.wait(timeout=seconds)
        for thread in self.threads:
            thread.join(timeout=seconds)
        return status, "".join(self.errors)

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        for pipe in (self.process.stdin, self.process.stdout, self.process.stderr):
            try:
                pipe.close()
            except OSError:
                pass  # what was still to be written has no reader any more


@pytest.fixture
def start():
    """Starts daemons and ends them after the test."""
    started = []

    def run(*args, **options):
        started.append(Daemon(*args, **options))
        return started[-1]

    yield run
    for daemon in started:
        daemon.close()


@pytest.fixture
def workers():
    """The PIDs of some CPU-bound processes."""
    count = 2 * len(os.sched_getaffinity(0))
    load = subprocess.Popen([STRESSGEN, "--workers", str(count), "--duration", "0"],
                            stdout=subprocess.DEVNULL)
    pids = []
    while len(pids) < count:
        time.sleep(0.02)
        out = subprocess.run(["ps", "-o", "pid=", "--ppid", str(load.pid)], capture_output=True,
                             text=True)
        pids = [int(pid) for pid in out.stdout.split()]
    yield pids
    load.terminate()
    load.wait()


def process(line, pid):
    return next((p for p in line["procs"] if p["pid"] == pid), None)


def wait_for_policy(pids, policy, seconds=5):
    """Waits until the kernel reports this policy for all of them."""
    end = time.monotonic() + seconds
    while {os.sched_getscheduler(pid) for pid in pids} != {policy}:
        assert time.monotonic() < end, [os.sched_getscheduler(pid) for pid in pids]
        time.sleep(0.05)


def test_a_line_per_sample(start, workers):
    daemon = start("--dry-run")
    first = daemon.wait_for(lambda line: True)
    assert (first["full"], first["enabled"], first["dry_run"]) == (True, True, True)
    assert process(first, os.getpid())["denied"]  # it has started the daemon
    lines = [daemon.lines.get(timeout=5) for _ in range(20)]
    # One sample can be late, but the deadlines are absolute: that does not move the ones after it.
    assert all(before["t"] < after["t"] for before, after in zip(lines, lines[1:]))
    assert 19 * 0.2 - 0.5 < lines[-1]["t"] - lines[0]["t"] < 19 * 0.2 + 2
    full = [line for line in lines if line["full"]]
    assert len(full) == 4  # once a second
    for pid in workers:
        seen = [process(line, pid) for line in lines]
        assert all(process(line, pid) for line in full)
        assert (seen[-1] or seen[-2])["act"] == "demote"
    assert max(full[-1]["cpus"]) > 50
    assert full[-1]["period_ms"] == 200


def test_commands(start, workers):
    daemon = start("--dry-run")
    daemon.say("disable")
    line = daemon.wait_for(lambda line: not line["enabled"] and line["full"])
    assert process(line, workers[0])["act"] == ""
    daemon.say("enable")
    daemon.wait_for(lambda line: line["enabled"])
    daemon.say(f"fg {workers[0]}")
    line = daemon.wait_for(lambda line: line["fg_pid"] == workers[0] and line["full"])
    assert (process(line, workers[0])["fg"], process(line, workers[0])["cls"]) == (True,
                                                                                  "INTERACTIVE")
    assert process(line, workers[1])["act"] == "demote"
    daemon.say("make coffee")
    daemon.say("period 50")
    daemon.wait_for(lambda line: line["period_ms"] == 50)
    daemon.say("quit")
    status, errors = daemon.wait()
    assert status == 0 and "not a command: make coffee" in errors and "ran for" in errors


def test_it_can_start_switched_off(start, workers):
    """The GUI starts it like this: first look, then switch it on."""
    daemon = start("--disabled")
    lines = [daemon.lines.get(timeout=5) for _ in range(12)]
    assert not any(line["enabled"] or line["changes"] for line in lines)
    daemon.say("enable")
    wait_for_policy(workers, os.SCHED_BATCH)


def test_it_obeys(start, workers):
    daemon = start()
    wait_for_policy(workers, os.SCHED_BATCH)
    line = daemon.wait_for(lambda line: line["full"] and process(line, workers[0])["act"])
    assert (process(line, workers[0])["policy"], process(line, workers[0])["nice"]) == ("BATCH", 10)
    for off, on in (("disable", "enable"), ("dryrun on", "dryrun off")):
        daemon.say(off)
        wait_for_policy(workers, os.SCHED_OTHER)
        daemon.say(on)
        wait_for_policy(workers, os.SCHED_BATCH)
    daemon.process.send_signal(signal.SIGTERM)
    assert daemon.wait()[0] == 0
    wait_for_policy(workers, os.SCHED_OTHER, 0)


def test_two_daemons(start, workers):
    first = start()
    wait_for_policy(workers, os.SCHED_BATCH)
    second = start("--dry-run")
    second.wait_for(lambda line: True)
    second.say("dryrun off")  # impossible: the first one holds the lock
    time.sleep(2)
    second.say("period 100")
    assert second.wait_for(lambda line: line["period_ms"] == 100)["dry_run"]
    second.say("quit")
    status, errors = second.wait()
    assert status == 0 and "the dry run goes on" in errors
    wait_for_policy(workers, os.SCHED_BATCH, 0)  # the second one has left everything alone
    first.say("quit")
    assert first.wait()[0] == 0


def test_the_gui_is_gone(start, workers):
    for end in ("stdin", "stdout"):
        daemon = start(read=False)
        wait_for_policy(workers, os.SCHED_BATCH)
        getattr(daemon.process, end).close()
        status, errors = daemon.wait()
        assert status == 0, errors
        wait_for_policy(workers, os.SCHED_OTHER, 0)


def unread(pipe):
    """How many bytes wait in a pipe."""
    count = array.array("i", [0])
    fcntl.ioctl(pipe, termios.FIONREAD, count)
    return count[0]


def test_the_gui_hangs(start, workers):
    daemon = start("--dry-run", "--period-ms", "10", read=False)
    end = time.monotonic() + 30
    before = -1
    while unread(daemon.process.stdout) != before:  # until the daemon does not write any more
        assert time.monotonic() < end
        before = unread(daemon.process.stdout)
        time.sleep(0.5)
    assert before > 60000
    daemon.threads.append(threading.Thread(target=daemon.read_lines))
    daemon.threads[-1].start()
    line = daemon.wait_for(lambda line: line["skipped"] > 0)
    assert line["dropped"] < line["skipped"]  # the daemon itself has gone on all the time
    daemon.say("quit")
    assert daemon.wait()[0] == 0


def test_a_terminal_that_is_stopped(workers):
    """Ctrl+S: the daemon waits in the middle of a write. If it has to end, it still cleans up."""
    reader, terminal = pty.openpty()
    daemon = subprocess.Popen([HEADROOMD, "--json"], text=True, stdin=subprocess.PIPE,
                              stdout=terminal, stderr=subprocess.PIPE)
    try:
        while {os.sched_getscheduler(pid) for pid in workers} != {os.SCHED_BATCH}:
            os.read(reader, 65536)
        termios.tcflow(terminal, termios.TCOOFF)
        time.sleep(1.5)
        daemon.send_signal(signal.SIGTERM)
        _, errors = daemon.communicate(timeout=5)
    finally:
        daemon.kill()
        os.close(terminal)
        os.close(reader)
    assert daemon.returncode == 0, errors
    wait_for_policy(workers, os.SCHED_OTHER, 0)
