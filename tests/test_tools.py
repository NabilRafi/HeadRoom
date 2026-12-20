"""build/latprobe, build/stressgen, bench/run_bench.py and bench/plot.py, with very short runs.

Run `make` first, then `.venv/bin/pytest`. Needs Linux, but no root.
"""

import csv
import gzip
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="Linux tools")

ROOT = Path(__file__).resolve().parent.parent
LATPROBE = ROOT / "build" / "latprobe"
STRESSGEN = ROOT / "build" / "stressgen"


def run(*args, **options):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=60,
                          **options)


def children(pid):
    out = run("ps", "-o", "pid=", "--ppid", pid).stdout
    return [int(p) for p in out.split()]


def wait_until(condition, seconds=5):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if condition():
            return True
        time.sleep(0.02)
    return False


def exists(pid):
    """Is the process there and not just a zombie?"""
    try:
        return Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()[0] != "Z"
    except OSError:
        return False


# ---- latprobe ----


def read_frames(path):
    with open(path) as f:
        return [{k: float(v) for k, v in row.items()} for row in csv.DictReader(f)]


def test_latprobe_records_every_frame(tmp_path):
    out = tmp_path / "frames.csv"
    before = time.monotonic()
    done = run(LATPROBE, "--duration", 1, "--warmup", 1, "--period-us", 4000, "--out", out)
    assert done.returncode == 0, done.stderr
    frames = read_frames(out)
    assert len(frames) == 500  # the warm-up is in the file
    assert done.stdout.startswith("250 frames")  # but not in the summary
    for i, frame in enumerate(frames):
        assert frame["t_s"] == pytest.approx(frames[0]["t_s"] + i * 0.004, abs=2e-6)
        assert frame["lateness_us"] >= 0 and frame["runq_us"] >= 0
        assert frame["response_us"] >= frame["lateness_us"] + 500  # wake up, then 500 us of work
    assert before < frames[0]["t_s"] < time.monotonic()  # the clock that Python uses too


def test_latprobe_summary_matches_the_file(tmp_path):
    sys.path.insert(0, str(ROOT / "bench"))
    import run_bench
    out = tmp_path / "frames.csv"
    done = run(LATPROBE, "--duration", 1, "--out", out)
    ours = run_bench.summarize_frames(out, 0, 5000)
    rows = {line.split()[0]: [float(v) for v in line.split()[1:]]
            for line in done.stdout.splitlines()[2:]}
    for name in ("lateness", "runq", "response"):
        assert rows[name] == pytest.approx(list(ours[name + "_us"].values()), abs=0.11)


def test_latprobe_stops_early_and_keeps_what_it_has(tmp_path):
    out = tmp_path / "frames.csv"
    probe = subprocess.Popen([LATPROBE, "--duration", "60", "--out", out], stdout=subprocess.PIPE,
                             text=True)
    time.sleep(0.6)
    assert len(os.listdir(f"/proc/{probe.pid}/task")) == 1  # single-threaded, as SPEC F7 wants
    probe.send_signal(signal.SIGTERM)
    text, _ = probe.communicate(timeout=5)
    assert probe.returncode == 0 and " frames, " in text
    assert 20 < len(read_frames(out)) < 6000  # more than nothing, less than half of the 60 s


def test_latprobe_live_shows_the_frames_while_it_runs(tmp_path):
    out = tmp_path / "frames.csv"
    probe = subprocess.Popen([LATPROBE, "--duration", "60", "--live", "--out", out],
                             stdout=subprocess.PIPE, text=True)
    early = [probe.stdout.readline() for _ in range(100)]
    assert probe.poll() is None  # still running
    probe.send_signal(signal.SIGTERM)
    rest, _ = probe.communicate(timeout=5)
    assert probe.returncode == 0
    lines = "".join(early) + rest
    assert (out.read_text().split("\n", 1)[1]).startswith(lines)  # the same frames, in order


def test_latprobe_live_never_waits_for_its_reader(tmp_path):
    out = tmp_path / "frames.csv"
    probe = subprocess.Popen([LATPROBE, "--duration", "2", "--period-us", "200", "--work-us", "0",
                              "--live", "--out", out], stdout=subprocess.PIPE)
    start = time.monotonic()
    assert probe.wait(timeout=10) == 0 and time.monotonic() - start < 5  # nobody reads
    assert len(read_frames(out)) == 10000  # far more than the pipe can hold
    gone = subprocess.Popen([LATPROBE, "--duration", "60", "--live", "--out", out],
                            stdout=subprocess.PIPE)
    gone.stdout.close()
    assert gone.wait(timeout=5) == 0 and len(read_frames(out)) < 1000


@pytest.mark.parametrize("args", [["--period-us", "5"], ["--duration", "0"], ["--duration", "x"],
                                  ["--nonsense"], ["extra"]])
def test_latprobe_refuses_wrong_options(args):
    done = run(LATPROBE, *args)
    assert done.returncode == 2 and "usage" in done.stderr


# ---- stressgen ----


def stress(*args):
    done = run(STRESSGEN, *args)
    assert done.returncode == 0, done.stderr
    return json.loads(done.stdout)


def test_stressgen_work_depends_only_on_the_seed():
    def checksums(seed):
        return sorted(r["checksum"] for r in stress("--workers", 3, "--duration", 1, "--seed",
                                                    seed)["results"])
    first = checksums(7)
    assert len(set(first)) == 3 and 0 not in first
    assert checksums(7) == first
    assert checksums(1000) != first


def test_stressgen_counts_only_after_the_warmup():
    start = time.monotonic()
    result = stress("--workers", 2, "--warmup", 1, "--duration", 1)
    assert time.monotonic() - start >= 2
    for worker in result["results"]:
        assert worker["units"] > 0 and worker["seconds"] == pytest.approx(1, abs=0.2)
    total = sum(w["units"] / w["seconds"] for w in result["results"])
    assert result["cpu_units_per_s"] == pytest.approx(total, rel=0.01)
    assert result["cpu_units"] == sum(w["units"] for w in result["results"])


def test_stressgen_mixed_does_disk_io(tmp_path):
    result = stress("--workers", 4, "--kind", "mixed", "--duration", 1, "--io-dir", tmp_path)
    assert sorted(w["kind"] for w in result["results"]) == ["cpu", "cpu", "io", "io"]
    assert result["cpu_units"] > 0 and result["io_units"] > 0
    assert list(tmp_path.iterdir()) == []  # its files are gone
    failed = run(STRESSGEN, "--workers", 2, "--kind", "mixed", "--io-dir", tmp_path / "missing",
                 "--duration", 1)
    assert failed.returncode == 1 and failed.stdout == ""


def test_stressgen_stops_on_sigterm_with_a_result():
    parent = subprocess.Popen([STRESSGEN, "--workers", "3", "--duration", "0"],
                              stdout=subprocess.PIPE, text=True)
    assert wait_until(lambda: len(children(parent.pid)) == 3)
    workers = children(parent.pid)
    time.sleep(0.5)
    for pid in workers:  # this is the name that ps and our GUI show
        assert Path(f"/proc/{pid}/comm").read_text() == "stressgen\n"
    parent.send_signal(signal.SIGTERM)
    text, _ = parent.communicate(timeout=10)
    assert parent.returncode == 0 and json.loads(text)["cpu_units"] > 0
    assert not any(exists(pid) for pid in workers)


def test_stressgen_workers_never_outlive_the_parent():
    parent = subprocess.Popen([STRESSGEN, "--workers", "3", "--duration", "0"],
                              stdout=subprocess.DEVNULL)
    assert wait_until(lambda: len(children(parent.pid)) == 3)
    workers = children(parent.pid)
    time.sleep(0.2)  # let all of them finish their set-up
    parent.kill()
    parent.wait()
    assert wait_until(lambda: not any(exists(pid) for pid in workers))


def test_stressgen_never_outlives_its_own_parent():
    """A GUI that crashes, here a Python program killed with SIGKILL, leaves no load behind."""
    starter = subprocess.Popen(
        [sys.executable, "-c", "import subprocess, sys, time\n"
         f"load = subprocess.Popen(['{STRESSGEN}', '--workers', '2', '--duration', '0'],"
         " stdout=subprocess.DEVNULL)\n"
         "print(load.pid, flush=True)\n"
         "time.sleep(60)\n"], stdout=subprocess.PIPE, text=True)
    load = int(starter.stdout.readline())
    assert wait_until(lambda: len(children(load)) == 2)
    workers = children(load)
    time.sleep(0.2)
    starter.kill()
    starter.wait()
    assert wait_until(lambda: not any(exists(pid) for pid in [load, *workers]))


def group_gone(pgid):
    try:
        os.killpg(pgid, 0)
    except ProcessLookupError:
        return True
    return False


def test_stressgen_stops_also_while_it_starts_its_workers():
    """A stop that comes while the workers are being started reaches all of them, also a worker
    between fork() and execve(), and then the parent ends too."""
    for attempt in range(30):
        load = subprocess.Popen([STRESSGEN, "--workers", "32", "--duration", "0"],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                start_new_session=True)
        try:
            time.sleep(attempt * 0.0005)  # 0 to 15 ms: at another point of the start each time
            load.terminate()
            load.wait(timeout=10)  # it ends only after every worker has ended
            assert wait_until(lambda: group_gone(load.pid))
        finally:
            if load.poll() is None or not group_gone(load.pid):
                os.killpg(load.pid, signal.SIGKILL)  # what was left behind
                load.wait()


def test_stressgen_gives_no_result_if_a_worker_dies():
    parent = subprocess.Popen([STRESSGEN, "--workers", "3", "--duration", "2"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert wait_until(lambda: len(children(parent.pid)) == 3)
    os.kill(children(parent.pid)[1], signal.SIGKILL)
    text, errors = parent.communicate(timeout=10)
    assert parent.returncode == 1 and text == "" and "no result" in errors


# ---- run_bench ----


def bench(*args):
    return run(sys.executable, ROOT / "bench" / "run_bench.py", *args)


def plot(folder):
    """Runs plot.py and returns the names of the files it has made."""
    done = run(sys.executable, ROOT / "bench" / "plot.py", folder)
    assert done.returncode == 0, done.stderr
    return {Path(line).name for line in done.stdout.splitlines()}


def test_run_bench_writes_raw_data_summary_and_machine(tmp_path):
    out = tmp_path / "result"
    done = bench("--scenario", "idle,loaded-spare", "--modes", "default", "--runs", 2,
                 "--duration", 1, "--warmup", 1, "--cooldown", 0, "--host", "test host",
                 "--out", out)
    assert done.returncode == 0, done.stderr
    summary = json.loads((out / "summary.json").read_text())
    assert set(summary["scenarios"]) == {"idle", "loaded-spare"}
    for name, modes in summary["scenarios"].items():
        runs = modes["default"]["runs"]
        assert len(runs) == 2
        for result in runs:
            with gzip.open(out / result["csv"], "rt") as f:
                assert len(f.readlines()) == 1 + 400  # 2 s of frames every 5 ms
            assert result["frames"] == 200
            assert ("cpu_units_per_s" in result) == (name != "idle")
        p99 = [r["lateness_us"]["p99"] for r in runs]
        assert modes["default"]["median"]["lateness_us"]["p99"] == pytest.approx(sum(p99) / 2)
        assert modes["default"]["max"]["lateness_us"]["p99"] == pytest.approx(max(p99))
    spare = summary["scenarios"]["loaded-spare"]["default"]["runs"][0]
    assert spare["workers"] == 2 * (len(os.sched_getaffinity(0)) - 1)

    machine = json.loads((out / "env.json").read_text())
    assert machine["host"] == "test host" and machine["cpus"] == os.cpu_count()
    for key in ("kernel", "arch", "virtualization", "clock_source", "cgroup", "commit"):
        assert machine[key], key
    assert plot(out) == {"tables.md"}  # nothing to compare, so no figures
    assert f"{modes['default']['median']['lateness_us']['p99'] / 1000:.1f} (" in (
        out / "tables.md").read_text()


def test_run_bench_goes_on_after_an_interruption(tmp_path):
    out = tmp_path / "result"
    common = ("--scenario", "idle,loaded-spare", "--modes", "default", "--duration", 1, "--warmup", 0,
              "--cooldown", 0, "--out", out)
    assert bench(*common, "--runs", 2).returncode == 0
    summary = json.loads((out / "summary.json").read_text())
    first = summary["scenarios"]["idle"]["default"]["runs"][0]
    # As if it had been stopped in the middle of the second round.
    del summary["scenarios"]["loaded-spare"]["default"]["runs"][1]
    (out / "summary.json").write_text(json.dumps(summary))
    (out / "loaded-spare" / "default-2.csv.gz").rename(out / "loaded-spare" / "default-2.csv")

    other = bench(*common, "--runs", 3, "--resume", "--warmup", 1)
    assert other.returncode == 1 and "other settings" in other.stderr
    done = bench(*common, "--runs", 3, "--resume")
    assert done.returncode == 0 and "1 rounds are there" in done.stdout, done.stderr
    summary = json.loads((out / "summary.json").read_text())
    for name in ("idle", "loaded-spare"):
        assert len(summary["scenarios"][name]["default"]["runs"]) == 3
        assert {path.name for path in (out / name).iterdir()} == {
            f"default-{number}.csv.gz" for number in (1, 2, 3)}
    assert summary["scenarios"]["idle"]["default"]["runs"][0] == first
    machine = json.loads((out / "env.json").read_text())
    assert len(machine["resumed"]) == 1 and machine["resumed"][0]["commit"]


def test_run_bench_compiles(tmp_path):
    out = tmp_path / "result"
    done = bench("--scenario", "compile", "--modes", "default", "--runs", 1, "--duration", 3,
                 "--warmup", 2, "--out", out)
    assert done.returncode == 0, done.stderr
    result = json.loads((out / "summary.json").read_text())["scenarios"]["compile"]["default"]
    assert result["median"]["files_per_s"] > 0.1
    assert run("pgrep", "-f", "hr-compile-").stdout == ""
    assert list(Path(tempfile.gettempdir()).glob("hr-compile-*")) == []


@pytest.mark.skipif("HR_ROOT_TESTS" not in os.environ,
                    reason="starts headroomd as root: set HR_ROOT_TESTS=1 if sudo may do that")
def test_run_bench_with_the_daemon(tmp_path):
    out = tmp_path / "result"
    modes = ["optimized", "nice-only", "nice-batch", "reserve-core"]
    done = bench("--modes", ",".join(modes), "--runs", 1, "--duration", 1, "--warmup", 2,
                 "--cooldown", 0, "--out", out)
    assert done.returncode == 0, done.stderr
    summary = json.loads((out / "summary.json").read_text())["scenarios"]["loaded"]
    log = {mode: (out / "loaded" / f"{mode}-1.log").read_text() for mode in modes}
    for mode in modes:
        result = summary[mode]["runs"][0]
        assert result["workers_demoted"] == result["workers"] and result["daemon_cpu_pct"] > 0
        assert result["daemon_setter_calls"] > result["workers"]  # each of them, and the probe
        assert ("SCHED_BATCH" in log[mode]) == (mode != "nice-only")
        assert ("cgroup /headroom" in log[mode]) == (mode in ("optimized", "reserve-core"))
        assert ("not on CPU" in log[mode]) == (mode == "reserve-core")
    assert run("pgrep", "-x", "headroomd").stdout == ""


@pytest.mark.skipif("HR_ROOT_TESTS" not in os.environ, reason="starts headroomd as root")
def test_run_bench_switching_reaction_and_figures(tmp_path):
    out = tmp_path / "result"
    done = bench("--modes", "default,optimized,floor,nice-only,switching", "--reaction", 2,
                 "--runs", 1, "--duration", 4, "--warmup", 2, "--cooldown", 0, "--out", out)
    assert done.returncode == 0, done.stderr
    summary = json.loads((out / "summary.json").read_text())
    assert len(summary["reaction_s"]["runs"]) == 2 and summary["reaction_s"]["max"] < 2
    result = summary["scenarios"]["loaded"]["switching"]["runs"][0]
    assert [phase["on"] for phase in result["switches"]] == [False, True, False, True]
    # Every worker and the probe are changed, changed back and changed again, with one call each.
    assert result["daemon_setter_calls"] >= 3 * (result["workers"] + 1)
    with gzip.open(out / result["csv"], "rt") as f:
        times = [float(line.split(",")[0]) for line in f.readlines()[1:]]
    assert times[0] < result["switches"][0]["t"] < result["switches"][-1]["t"] < times[-1]
    assert plot(out) == {"percentiles.png", "cdf.png", "parts.png", "timeline.png", "tables.md"}
    assert "p99 lateness went from" in (out / "tables.md").read_text()


def test_run_bench_refuses_nonsense(tmp_path):
    for args in (["--scenario", "nope"], ["--modes", "nope"], ["--runs", "0"], ["--plan", "nope"]):
        assert bench(*args, "--out", tmp_path / "x").returncode == 2
    assert bench("--resume", "--out", tmp_path / "x").returncode == 2  # nothing is there
    other = subprocess.Popen([LATPROBE, "--duration", "10"], stdout=subprocess.DEVNULL)
    try:
        done = bench("--modes", "default", "--runs", 1, "--duration", 1, "--out", tmp_path / "x")
        assert done.returncode == 1 and "already running" in done.stderr
    finally:
        other.terminate()
        other.wait()
    assert not (tmp_path / "x").exists()
