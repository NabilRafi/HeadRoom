"""headroomd --dump against what ps and the kernel say about the same processes.

Run `make` first, then `.venv/bin/pytest`. Needs Linux, but no root.
"""

import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="needs /proc")

HEADROOMD = Path(__file__).resolve().parent.parent / "build" / "headroomd"

# Ch5: the scheduling classes, as ps abbreviates them and as headroomd names them.
POLICIES = {"TS": "OTHER", "FF": "FIFO", "RR": "RR", "B": "BATCH", "ISO": "ISO", "IDL": "IDLE",
            "DLN": "DEADLINE", "EXT": "EXT"}

# The main thread sleeps while 4 others compute (pbkdf2 runs without Python's global lock).
FOUR_BUSY_THREADS = """
import hashlib, threading, time
for _ in range(4):
    work = ("sha256", b"password", b"salt", 10**9)
    threading.Thread(target=hashlib.pbkdf2_hmac, args=work, daemon=True).start()
print("ready", flush=True)
time.sleep(60)
"""


def dump():
    """One snapshot: {pid: process}."""
    out = subprocess.run([HEADROOMD, "--dump", "--json"], check=True, capture_output=True, text=True)
    return {p["pid"]: p for p in json.loads(out.stdout)["procs"]}


def ps():
    """{pid: (nice, policy, cpu, seconds of CPU time, name)}; nice is None where ps prints '-'."""
    out = subprocess.run(["ps", "-eo", "pid=,ni=,cls=,psr=,cputimes=,comm="], check=True,
                         capture_output=True, text=True)
    result = {}
    for line in out.stdout.splitlines():
        pid, nice, cls, cpu, seconds, name = line.split(None, 5)
        result[int(pid)] = (None if nice == "-" else int(nice), POLICIES.get(cls), int(cpu),
                            int(seconds), name)
    return result


def times_scheduled(pid):
    """How often the main thread of a process has been put on a CPU, or None if it is gone."""
    try:
        return int(Path(f"/proc/{pid}/schedstat").read_text().split()[2])
    except (OSError, IndexError):
        return None


@pytest.fixture
def start():
    """Starts processes and kills them after the test."""
    started = []

    def run(*args, **options):
        started.append(subprocess.Popen(args, **options))
        return started[-1]

    yield run
    for process in started:
        process.kill()
        process.communicate()


def test_agrees_with_ps():
    # The counters are read outside the two ps calls, so "not scheduled" covers both of them.
    pids = [int(entry.name) for entry in Path("/proc").iterdir() if entry.name.isdigit()]
    runs_before = {pid: times_scheduled(pid) for pid in pids}
    before = ps()
    ours = dump()
    after = ps()
    runs_after = {pid: times_scheduled(pid) for pid in pids}

    same = [pid for pid in ours if pid in before and pid in after]
    assert len(same) >= 10
    on_same_cpu = 0
    for pid in same:
        p, old, new = ours[pid], before[pid], after[pid]
        assert p["nice"] in (old[0], new[0]) or old[0] is None, f"nice of {old}"
        assert p["policy"] in (old[1], new[1]), f"policy of {old}"
        assert old[3] - 1 <= p["cpu_ms"] / 1000 <= new[3] + 1.1, f"CPU time of {old}"
        # A process that has not run in between cannot have moved to another CPU either.
        if runs_before.get(pid) is not None and runs_before[pid] == runs_after[pid]:
            assert p["cpu_last"] == old[2], f"CPU of {old}"
            on_same_cpu += 1
    assert on_same_cpu >= 10


def test_lists_every_process_but_no_kernel_threads():
    before = ps()
    ours = dump()
    after = ps()
    for pid in before.keys() & after.keys():
        try:
            flags = Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()[6]
        except OSError:
            continue  # it has just exited
        is_kernel_thread = int(flags) & 0x00200000 != 0  # PF_KTHREAD
        assert (pid in ours) != is_kernel_thread, after[pid]


def test_sees_nice_policy_and_affinity(start):
    cpu = max(os.sched_getaffinity(0))

    def low_priority():
        os.nice(7)
        os.sched_setscheduler(0, os.SCHED_BATCH, os.sched_param(0))
        os.sched_setaffinity(0, {cpu})

    child = start("sleep", "60", preexec_fn=low_priority)
    p = dump()[child.pid]
    assert (p["comm"], p["nice"], p["policy"], p["cpu_last"]) == ("sleep", 7, "BATCH", cpu)
    assert p["ppid"] == os.getpid()


def test_counts_the_time_of_all_threads(start):
    child = start(sys.executable, "-c", FOUR_BUSY_THREADS, stdout=subprocess.PIPE, text=True)
    assert child.stdout.readline() == "ready\n"
    first = dump()[child.pid]
    second = dump()[child.pid]
    while second["cpu_ms"] < first["cpu_ms"] + 500:
        second = dump()[child.pid]
    assert second["threads"] == 5
    ran = second["run_ms"] - first["run_ms"]
    assert ran == pytest.approx(second["cpu_ms"] - first["cpu_ms"], rel=0.1)
    main_thread_ms = int(Path(f"/proc/{child.pid}/schedstat").read_text().split()[0]) / 1e6
    assert second["run_ms"] > main_thread_ms + 400


def test_table_and_exit_codes():
    table = subprocess.run([HEADROOMD, "--dump"], check=True, capture_output=True, text=True)
    lines = table.stdout.splitlines()
    assert lines[1].split()[:8] == ["PID", "COMM", "S", "NI", "POLICY", "CPU", "THR", "CLASS"]
    assert any(line.split()[:2] == ["1", "systemd"] for line in lines)
    for wrong in (["--nonsense"], ["extra"], ["--dump", "--dry-run"], ["--restore", "--dry-run"],
                  ["--dump", "--fg", "x"], ["--dump", "--period-ms", "1"]):
        result = subprocess.run([HEADROOMD, *wrong], capture_output=True, text=True, timeout=10)
        assert result.returncode == 2 and "usage" in result.stderr and result.stdout == ""
