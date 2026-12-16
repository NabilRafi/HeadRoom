#!/usr/bin/env python3
"""Runs the benchmark scenarios and writes every raw number to bench/results/<run id>/.

    python3 bench/run_bench.py --scenario loaded --modes default,optimized --runs 5 --duration 60

Method: docs/BENCHMARKING.md. One run starts the background load, then the latency probe and the
daemon, lets all of them warm up, measures, and stops everything. The modes take turns (A B A B ...),
so that slow changes of the machine hit all of them alike. All but the first need sudo without a
password prompt. Modes:
    default       the system as it is
    optimized     with headroomd: nice, SCHED_BATCH and a cgroup for batch jobs
    nice-only     headroomd changes only nice values
    nice-batch    the same and SCHED_BATCH
    reserve-core  optimized, and batch jobs stay off the CPU of the probe
    floor         reference only: the probe itself runs at real-time priority. No scheduler can do
                  better, so this shows how much of the latency comes from the machine.

The probe and the load are children of this script, so all of them share one session and one CPU
cgroup. In different cgroups the kernel would first divide the CPU between the groups, and the
benchmark would measure that.

Writes <scenario>/<mode>-<run>.csv.gz (every frame of the probe), the log of the daemon next to it,
summary.json and env.json.
"""

import argparse
import gzip
import json
import math
import os
import platform
import re
import shutil
import signal
import statistics
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
# The modes that use headroomd, and what it is started with. The probe is always the foreground app.
DAEMON_MODES = {
    "optimized": [],
    "nice-only": ["--no-cgroup", "--config", str(ROOT / "bench" / "nice-only.conf")],
    "nice-batch": ["--no-cgroup"],
    "reserve-core": ["--reserve-core"],
}
MODES = ("default", *DAEMON_MODES, "floor")
COLUMNS = ("lateness_us", "runq_us", "response_us")
PERCENTILES = {"p50": 0.5, "p95": 0.95, "p99": 0.99, "p99.9": 0.999}


class BenchError(Exception):
    """The benchmark cannot go on; the message says why."""


# ---- the machine ----


def read_text(path):
    """The text of a file, or None if it cannot be read."""
    try:
        return Path(path).read_text().strip()
    except OSError:
        return None


def output_of(*command):
    """What a command prints, or None if it is missing or fails."""
    try:
        done = subprocess.run(command, capture_output=True, text=True, check=True, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout.strip()


def cpu_model():
    for line in (output_of("lscpu") or "").splitlines():
        if line.startswith("Model name:"):
            return line.split(":", 1)[1].strip()
    return None


def kernel_options(*names):
    """Options such as CONFIG_HZ from the configuration of the running kernel."""
    found = {}
    for line in (read_text(f"/boot/config-{platform.release()}") or "").splitlines():
        name, _, value = line.partition("=")
        if name in names:
            found[name] = value
    return found


def describe_machine(host):
    """Everything that can influence the numbers (BENCHMARKING.md, machine setup)."""
    sched = "/sys/kernel/debug/sched/"
    return {
        "date": datetime.now().astimezone().isoformat(timespec="seconds"),
        "commit": output_of("git", "-C", str(ROOT), "describe", "--always", "--dirty")
        or read_text(ROOT / ".commit"),
        "kernel": platform.release(),
        "kernel_build": platform.version(),
        "kernel_command_line": read_text("/proc/cmdline"),
        "kernel_config": kernel_options("CONFIG_HZ", "CONFIG_PREEMPT_LAZY", "CONFIG_PREEMPT_DYNAMIC"),
        "preemption": output_of("sudo", "-n", "cat", sched + "preempt"),
        "base_slice_ns": output_of("sudo", "-n", "cat", sched + "base_slice_ns"),
        "distro": platform.freedesktop_os_release().get("PRETTY_NAME"),
        "arch": platform.machine(),
        "virtualization": output_of("systemd-detect-virt") or "none",
        "host": host,
        "cpu_model": cpu_model(),
        "cpus": os.cpu_count(),
        "memory_mib": os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") // 2**20,
        "clock_source": read_text(
            "/sys/devices/system/clocksource/clocksource0/current_clocksource"),
        "governor": read_text("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"),
        "autogroup": read_text("/proc/sys/kernel/sched_autogroup_enabled"),
        "cgroup": read_text("/proc/self/cgroup"),
        "load_average": read_text("/proc/loadavg"),
    }


def check_ready(modes):
    for name in ("latprobe", "stressgen", "headroomd"):
        if not (BUILD / name).exists():
            raise BenchError(f"build/{name} is missing: run make first")
        pids = output_of("pgrep", "-x", name)
        if pids:
            raise BenchError(f"{name} is already running (pid {pids.split()[0]}): stop it first")
    if set(modes) != {"default"} and output_of("sudo", "-n", "true") is None:
        raise BenchError("only the mode 'default' works without sudo, and sudo must not ask for a "
                         "password (try: sudo -v)")


# ---- one run ----


def percentiles(values):
    """Nearest rank, as in tools/latprobe.c."""
    ordered = sorted(values)
    last = len(ordered) - 1
    result = {name: ordered[min(int(p * len(ordered)), last)] for name, p in PERCENTILES.items()}
    result["max"] = ordered[-1]
    return result


def summarize_frames(csv_path, warmup_frames, period_us):
    """The percentiles of every column, without the warm-up."""
    lines = csv_path.read_text().splitlines()
    names = lines[0].split(",")
    frames = [[float(v) for v in line.split(",")] for line in lines[1 + warmup_frames:]]
    if not frames:
        raise BenchError(f"{csv_path}: no frames after the warm-up")
    result = {"frames": len(frames)}
    for column in COLUMNS:
        result[column] = percentiles([frame[names.index(column)] for frame in frames])
    late = names.index("lateness_us")
    result["missed_pct"] = 100 * sum(frame[late] > period_us for frame in frames) / len(frames)
    return result


def compress(path):
    """Replaces a file by a .gz and returns the new path."""
    packed = path.with_name(path.name + ".gz")
    with open(path, "rb") as source, gzip.open(packed, "wb") as target:
        shutil.copyfileobj(source, target)
    path.unlink()
    return packed


def start_load(load, cpus, seed, warmup):
    """Starts the background load; it runs until it gets SIGTERM. None if there is no load."""
    if load is None:
        return None
    workers = load["workers_per_cpu"] * len(cpus)
    return subprocess.Popen(
        [BUILD / "stressgen", "--kind", load["kind"], "--workers", str(workers), "--duration", "0",
         "--warmup", str(warmup), "--seed", str(seed)],
        stdout=subprocess.PIPE, text=True)


def stop_load(process):
    """Stops the load and returns its result."""
    process.send_signal(signal.SIGTERM)
    out, _ = process.communicate(timeout=30)
    if process.returncode != 0:
        raise BenchError("the background load failed")
    return json.loads(out)


def count_demoted(load):
    """How many workers of the background load have got a higher nice value?"""
    workers = read_text(f"/proc/{load.pid}/task/{load.pid}/children").split()
    return sum(os.getpriority(os.PRIO_PROCESS, int(pid)) > 0 for pid in workers)


class Daemon:
    """headroomd, running as root, with the probe as the foreground app."""

    def __init__(self, mode, probe_pid, log_path):
        self.log_path = log_path
        with open(log_path, "w") as log:
            self.sudo = subprocess.Popen(
                ["sudo", "-n", BUILD / "headroomd", "--verbose", "--fg", str(probe_pid),
                 *DAEMON_MODES[mode]], stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        self.pid = None
        while self.pid is None:
            if self.sudo.poll() is not None:
                raise BenchError(f"headroomd does not start, see {log_path}")
            time.sleep(0.05)
            self.pid = output_of("pgrep", "-x", "headroomd") or None

    def cpu_seconds(self):
        """The CPU time of all its threads so far, counted by the kernel."""
        files = Path(f"/proc/{self.pid}/task").glob("*/schedstat")
        return sum(int(read_text(path).split()[0]) for path in files) / 1e9

    def stop(self):
        """Ends the daemon, which then gives every process its own settings back."""
        if self.sudo.poll() is None:
            subprocess.run(["sudo", "-n", "kill", "-TERM", self.pid], check=True)
        if self.sudo.wait(timeout=30) != 0:
            raise BenchError(f"headroomd has failed, see {self.log_path}")

    def setter_calls(self):
        """How many system calls it made to change priorities, according to its log."""
        return int(re.search(r"made (\d+) system calls", self.log_path.read_text()).group(1))


def run_once(scenario, mode, probe, args, csv_path):
    """One measurement. Returns its numbers."""
    cpus = sorted(os.sched_getaffinity(0))
    use = cpus[:len(cpus) - scenario.get("spare_cpus", 0)]
    os.sched_setaffinity(0, use)  # the children inherit it
    load = frames = daemon = None
    result = {}
    try:
        load = start_load(scenario["load"], use, args.seed, args.warmup)
        frames = subprocess.Popen(
            [BUILD / "latprobe", "--period-us", str(probe["period_us"]), "--work-us",
             str(probe["work_us"]), "--duration", str(args.duration), "--warmup", str(args.warmup),
             "--out", csv_path], stdout=subprocess.DEVNULL)
        if mode == "floor":
            subprocess.run(["sudo", "-n", "chrt", "--fifo", "--pid", "10", str(frames.pid)],
                           check=True)
        elif mode in DAEMON_MODES:
            daemon = Daemon(mode, frames.pid, csv_path.with_suffix(".log"))
        time.sleep(args.warmup)
        used, since = daemon.cpu_seconds() if daemon else 0, time.monotonic()
        if frames.wait(timeout=args.duration + 60) != 0:
            raise BenchError("the latency probe failed")
        if daemon is not None:
            used = daemon.cpu_seconds() - used
            result["daemon_cpu_pct"] = 100 * used / (time.monotonic() - since)
        if load is not None:
            if load.poll() is not None:
                raise BenchError("the background load ended too early")
            result["workers_demoted"] = count_demoted(load)
            done = stop_load(load)
            for key in ("workers", "cpu_units_per_s", "io_units_per_s"):
                result[key] = done[key]
    finally:
        for process in (frames, load):
            if process is not None and process.poll() is None:
                process.terminate()
                process.wait()
        if daemon is not None:
            daemon.stop()
        os.sched_setaffinity(0, cpus)
    if daemon is not None:
        result["daemon_setter_calls"] = daemon.setter_calls()
    warmup_frames = args.warmup * 1000000 // probe["period_us"]
    result.update(summarize_frames(csv_path, warmup_frames, probe["period_us"]))
    result["csv"] = str(compress(csv_path).relative_to(args.out))
    return result


# ---- all runs ----


def combine(runs, how):
    """Applies how (e.g. the median) to every number of several runs."""
    result = {}
    for key, value in runs[0].items():
        if isinstance(value, dict):
            result[key] = combine([run[key] for run in runs], how)
        elif isinstance(value, (int, float)):
            result[key] = round(how(run[key] for run in runs), 3)
    return result


def write_json(path, data):
    path.write_text(json.dumps(data, indent=1) + "\n")


def print_run(name, mode, number, result):
    late, runq = result["lateness_us"], result["runq_us"]
    units, cost = result.get("cpu_units_per_s"), result.get("daemon_cpu_pct")
    print(f"{name:13} {mode:12} {number:3}  lateness p50 {late['p50'] / 1e3:6.2f}  "
          f"p95 {late['p95'] / 1e3:6.2f}  p99 {late['p99'] / 1e3:6.2f} ms   "
          f"run queue p95 {runq['p95'] / 1e3:6.2f}  p99 {runq['p99'] / 1e3:6.2f} ms   "
          f"late frames {result['missed_pct']:5.1f}%"
          + (f"   {units:7.0f} units/s" if units else "")
          + (f"   daemon {cost:4.2f}% of a CPU" if cost is not None else ""), flush=True)


def run_all(scenarios, modes, probe, args):
    """Every scenario, mode and run. The summary is rewritten after each run, so that an interrupted
    benchmark keeps what it has."""
    runs = {name: {mode: [] for mode in modes} for name in scenarios}
    total = len(scenarios) * len(modes) * args.runs
    seconds = total * (args.warmup + args.duration + args.cooldown)
    print(f"{total} runs, about {math.ceil(seconds / 60)} min, results in {args.out}", flush=True)
    for number in range(1, args.runs + 1):
        for name, scenario in scenarios.items():
            for mode in modes:
                folder = args.out / name
                folder.mkdir(exist_ok=True)
                result = run_once(scenario, mode, probe, args, folder / f"{mode}-{number}.csv")
                runs[name][mode].append(result)
                print_run(name, mode, number, result)
                write_json(args.out / "summary.json", summarize(runs, probe, args))
                time.sleep(args.cooldown)


def summarize(runs, probe, args):
    summary = {"duration_s": args.duration, "warmup_s": args.warmup, "probe": probe, "scenarios": {}}
    for name, modes in runs.items():
        summary["scenarios"][name] = {
            mode: {"median": combine(done, statistics.median), "min": combine(done, min),
                   "max": combine(done, max), "runs": done}
            for mode, done in modes.items() if done}
    return summary


def parse_args(known):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--scenario", default="loaded", help="one or more of: " + ", ".join(known))
    parser.add_argument("--modes", default="default", help="one or more of: " + ", ".join(MODES))
    parser.add_argument("--runs", type=int, default=5, help="runs per scenario and mode (5)")
    parser.add_argument("--duration", type=int, default=60, help="seconds measured per run (60)")
    parser.add_argument("--warmup", type=int, default=5, help="seconds before that (5)")
    parser.add_argument("--cooldown", type=int, default=5, help="pause between two runs (5)")
    parser.add_argument("--seed", type=int, default=1, help="seed of the background load (1)")
    parser.add_argument("--host", default=os.environ.get("HR_BENCH_HOST"),
                        help="for a virtual machine: what it runs on, e.g. 'MacBook Pro, UTM'")
    parser.add_argument("--out", type=Path, help="results folder (bench/results/<date-time>)")
    args = parser.parse_args()
    args.scenario = args.scenario.split(",")
    args.modes = args.modes.split(",")
    for value in args.scenario:
        if value not in known:
            parser.error(f"unknown scenario '{value}'")
    for value in args.modes:
        if value not in MODES:
            parser.error(f"unknown mode '{value}'")
    if min(args.runs, args.duration) < 1 or min(args.warmup, args.cooldown) < 0:
        parser.error("--runs and --duration must be at least 1, pauses at least 0")
    if args.out is None:
        args.out = ROOT / "bench" / "results" / datetime.now().strftime("%Y%m%d-%H%M%S")
    return args


def main():
    config = yaml.safe_load((ROOT / "bench" / "scenarios.yaml").read_text())
    args = parse_args(config["scenarios"])
    try:
        check_ready(args.modes)
        args.out.mkdir(parents=True)
        machine = describe_machine(args.host)
        machine["command"] = " ".join(sys.argv)
        write_json(args.out / "env.json", machine)
        run_all({name: config["scenarios"][name] for name in args.scenario}, args.modes,
                config["probe"], args)
    except (BenchError, OSError, subprocess.SubprocessError) as error:
        print(f"run_bench: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nrun_bench: stopped; the runs finished so far are in summary.json", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
