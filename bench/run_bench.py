#!/usr/bin/env python3
"""Runs the benchmark scenarios and writes every raw number to bench/results/<run id>/.

    python3 bench/run_bench.py --scenario loaded --modes default,optimized --runs 5 --duration 60
    python3 bench/run_bench.py --plan final        a set of measurements from bench/scenarios.yaml
    python3 bench/run_bench.py --plan final --resume --out bench/results/<run id>   goes on with it

Method: docs/BENCHMARKING.md. One run starts the background load, then the latency probe and the
daemon, lets all of them warm up, measures, and stops everything. The modes take turns (A B A B ...),
so that slow changes of the machine hit all of them alike. All but the first need sudo without a
password prompt. Modes:
    default       the system as it is
    optimized     with headroomd: nice, SCHED_BATCH and a cgroup for batch jobs
    nice-only     headroomd changes only nice values
    nice-batch    the same and SCHED_BATCH
    reserve-core  optimized, and batch jobs stay off the CPU of the probe
    switching     headroomd is switched off, on, off and on again during the run
    floor         reference only: the probe itself runs at real-time priority. No scheduler can do
                  better, so this shows how much of the latency comes from the machine.

The probe and the load are children of this script, so all of them share one session and one CPU
cgroup. In different cgroups the kernel would first divide the CPU between the groups, and the
benchmark would measure that.

Writes <scenario>/<mode>-<run>.csv.gz (every frame of the probe), the log of the daemon next to it,
summary.json and env.json. bench/plot.py draws the figures from them.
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
import tempfile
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
    "switching": ["--json"],
}
PHASES = (False, True, False, True)  # mode switching: is the optimizer on?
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


def check_ready(args):
    for name in ("latprobe", "stressgen", "headroomd"):
        if not (BUILD / name).exists():
            raise BenchError(f"build/{name} is missing: run make first")
        pids = output_of("pgrep", "-x", name)
        if pids:
            raise BenchError(f"{name} is already running (pid {pids.split()[0]}): stop it first")
    modes = {mode for used in args.modes.values() for mode in used}
    if (modes != {"default"} or args.reaction) and output_of("sudo", "-n", "true") is None:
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


class Workers:
    """Background load: the processes of build/stressgen. They count their own work."""

    def __init__(self, load, cpus, args):
        self.count = load["workers_per_cpu"] * len(cpus)
        self.process = subprocess.Popen(
            [BUILD / "stressgen", "--kind", load["kind"], "--workers", str(self.count),
             "--duration", "0", "--warmup", str(args.warmup), "--seed", str(args.seed)],
            stdout=subprocess.PIPE, text=True)

    def begin(self):
        """The warm-up is over (stressgen knows that by itself)."""

    def demoted(self):
        """How many workers have got a higher nice value?"""
        pid = self.process.pid
        workers = (read_text(f"/proc/{pid}/task/{pid}/children") or "").split()
        return sum(os.getpriority(os.PRIO_PROCESS, int(worker)) > 0 for worker in workers)

    def stop(self):
        """Stops the load and returns what it has done since the warm-up."""
        demoted = self.demoted()
        self.process.send_signal(signal.SIGTERM)
        out, _ = self.process.communicate(timeout=30)
        if self.process.returncode != 0:
            raise BenchError("the background load failed")
        done = json.loads(out)
        result = {key: done[key] for key in ("workers", "cpu_units_per_s", "io_units_per_s")}
        return {"workers_demoted": demoted, **result}

    def clean_up(self):
        if self.process.poll() is None:
            self.process.terminate()
            self.process.wait()


class Compiler:
    """Background load: make -j builds the C code of this project again and again."""

    def __init__(self, load, cpus, args):
        del load, args
        self.folder = Path(tempfile.mkdtemp(prefix="hr-compile-"))
        self.log = self.folder / "log"
        self.before = self.since = 0
        build = (f"while make -C '{ROOT}' -B -j{len(cpus)} BUILD='{self.folder}/build' all; "
                 "do :; done")
        with open(self.log, "w") as log:
            # A process group of its own, so that all of it can be stopped at once.
            self.process = subprocess.Popen(["bash", "-c", build], stdout=log, stderr=log,
                                            process_group=0)

    def compiled(self):
        """How many files have been given to the compiler so far? make prints every command."""
        return self.log.read_text().count(" -c ")

    def begin(self):
        self.before, self.since = self.compiled(), time.monotonic()

    def stop(self):
        if self.process.poll() is not None:
            raise BenchError("the compilation failed:\n" + self.log.read_text()[-500:])
        rate = (self.compiled() - self.before) / (time.monotonic() - self.since)
        self.clean_up()
        return {"files_per_s": rate}

    def clean_up(self):
        if self.process.poll() is None:
            os.killpg(self.process.pid, signal.SIGTERM)
            self.process.wait()
        shutil.rmtree(self.folder, ignore_errors=True)


def start_load(load, cpus, args):
    """Starts the background load of a scenario, None if it has none."""
    if load is None:
        return None
    return (Compiler if load["kind"] == "compile" else Workers)(load, cpus, args)


class Daemon:
    """headroomd, running as root."""

    def __init__(self, mode, probe_pid, log_path):
        self.log_path = log_path
        self.talks = "--json" in DAEMON_MODES[mode]  # then it takes commands
        foreground = ["--fg", str(probe_pid)] if probe_pid else []
        with open(log_path, "w") as log:
            self.sudo = subprocess.Popen(
                ["sudo", "-n", BUILD / "headroomd", "--verbose", *foreground, *DAEMON_MODES[mode]],
                stdin=subprocess.PIPE if self.talks else subprocess.DEVNULL,
                stdout=subprocess.DEVNULL, stderr=log, text=True)
        self.pid = None
        while self.pid is None:
            if self.sudo.poll() is not None:
                raise BenchError(f"headroomd does not start, see {log_path}")
            time.sleep(0.05)
            self.pid = output_of("pgrep", "-x", "headroomd") or None

    def switch(self, on):
        self.sudo.stdin.write("enable\n" if on else "disable\n")
        self.sudo.stdin.flush()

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


def switch_on_and_off(daemon, seconds):
    """Mode switching: goes through the phases. Returns when each began (CLOCK_MONOTONIC)."""
    times = []
    for on in PHASES:
        daemon.switch(on)
        times.append({"t": time.monotonic(), "on": on})
        time.sleep(seconds / len(PHASES))
    return times


def run_once(scenario, mode, probe, args, csv_path):
    """One measurement. Returns its numbers."""
    cpus = sorted(os.sched_getaffinity(0))
    use = cpus[:len(cpus) - scenario.get("spare_cpus", 0)]
    os.sched_setaffinity(0, use)  # the children inherit it
    load = frames = daemon = None
    result = {}
    try:
        load = start_load(scenario["load"], use, args)
        frames = subprocess.Popen(
            [BUILD / "latprobe", "--period-us", str(probe["period_us"]), "--work-us",
             str(probe["work_us"]), "--duration", str(args.duration), "--warmup", str(args.warmup),
             "--out", csv_path], stdout=subprocess.DEVNULL)
        if mode == "floor":
            subprocess.run(["sudo", "-n", "chrt", "--fifo", "--pid", "10", str(frames.pid)],
                           check=True)
        elif mode in DAEMON_MODES:
            daemon = Daemon(mode, frames.pid, csv_path.with_suffix(".log"))
        if mode == "switching":
            daemon.switch(PHASES[0])
        time.sleep(args.warmup)
        if load is not None:
            load.begin()
        used, since = daemon.cpu_seconds() if daemon else 0, time.monotonic()
        if mode == "switching":
            result["switches"] = switch_on_and_off(daemon, args.duration)
        if frames.wait(timeout=args.duration + 60) != 0:
            raise BenchError("the latency probe failed")
        if daemon is not None:
            used = daemon.cpu_seconds() - used
            result["daemon_cpu_pct"] = 100 * used / (time.monotonic() - since)
        if load is not None:
            result.update(load.stop())
    finally:
        if frames is not None and frames.poll() is None:
            frames.terminate()
            frames.wait()
        if load is not None:
            load.clean_up()
        if daemon is not None:
            daemon.stop()
        os.sched_setaffinity(0, cpus)
    if daemon is not None:
        result["daemon_setter_calls"] = daemon.setter_calls()
    if mode == "switching":  # its frames belong to two modes, so their percentiles mean nothing
        result["csv"] = str(compress(csv_path).relative_to(args.out))
        return result
    warmup_frames = args.warmup * 1000000 // probe["period_us"]
    result.update(summarize_frames(csv_path, warmup_frames, probe["period_us"]))
    result["csv"] = str(compress(csv_path).relative_to(args.out))
    return result


def measure_reaction(load, count, args):
    """Starts a load while headroomd is running, again and again. How many seconds does it take until
    every worker has been demoted?"""
    cpus = sorted(os.sched_getaffinity(0))
    times = []
    daemon = Daemon("optimized", None, args.out / "reaction.log")
    try:
        for number in range(count):
            # Each start falls into another part of the sampling period.
            time.sleep(1 + 0.2 * number / count)
            since = time.monotonic()
            workers = start_load(load, cpus, args)
            try:
                while workers.demoted() < workers.count:
                    if time.monotonic() - since > 20:
                        raise BenchError("the workers are not demoted")
                    time.sleep(0.005)
                times.append(round(time.monotonic() - since, 3))
            finally:
                workers.clean_up()
    finally:
        daemon.stop()
    return times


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


def read_json(path):
    return json.loads(path.read_text())


def write_json(path, data):
    path.write_text(json.dumps(data, indent=1) + "\n")


def print_run(name, mode, number, result):
    if mode == "switching":
        print(f"{name:13} {mode:12} {number:3}  (for the timeline)", flush=True)
        return
    late, runq = result["lateness_us"], result["runq_us"]
    units, cost = throughput(result), result.get("daemon_cpu_pct")
    print(f"{name:13} {mode:12} {number:3}  lateness p50 {late['p50'] / 1e3:6.2f}  "
          f"p95 {late['p95'] / 1e3:6.2f}  p99 {late['p99'] / 1e3:6.2f} ms   "
          f"run queue p95 {runq['p95'] / 1e3:6.2f}  p99 {runq['p99'] / 1e3:6.2f} ms   "
          f"late frames {result['missed_pct']:5.1f}%"
          + (f"   {units:7.1f} {THROUGHPUT[throughput_key(result)]}" if units else "")
          + (f"   daemon {cost:4.2f}% of a CPU" if cost is not None else ""), flush=True)


def results_so_far(probe, args):
    """The runs of each mode, the number of finished rounds and the reaction time: nothing yet, or
    with --resume what an interrupted benchmark has left. Only whole rounds count, so every mode has
    been measured equally often and at about the same time."""
    if not args.resume:
        return {name: {mode: [] for mode in modes} for name, modes in args.modes.items()}, 0, {}
    old = read_json(args.out / "summary.json")
    if (old["duration_s"], old["warmup_s"], old["probe"]) != (args.duration, args.warmup, probe):
        raise BenchError(f"{args.out} was measured with other settings")
    runs = {name: {mode: old["scenarios"].get(name, {}).get(mode, {"runs": []})["runs"]
                   for mode in modes} for name, modes in args.modes.items()}
    rounds = min(len(done) for modes in runs.values() for done in modes.values())
    for name, modes in runs.items():
        for mode, done in modes.items():
            del done[rounds:]
            for path in (args.out / name).glob(f"{mode}-*"):
                if int(path.name[len(mode) + 1:].split(".")[0]) > rounds:
                    path.unlink()
    return runs, rounds, {key: old[key] for key in ("reaction_s",) if key in old}


def run_all(scenarios, probe, args, runs, rounds, extra):
    """Every scenario, mode and run. The summary is rewritten after each run, so that an interrupted
    benchmark keeps what it has."""
    total = sum(len(modes) for modes in args.modes.values()) * (args.runs - rounds)
    seconds = total * (args.warmup + args.duration + args.cooldown)
    print(f"{rounds} rounds are there, {total} runs to go, about {math.ceil(seconds / 60)} min, "
          f"results in {args.out}", flush=True)
    if args.reaction and not extra:
        times = measure_reaction(scenarios["loaded"]["load"], args.reaction, args)
        extra["reaction_s"] = {"median": statistics.median(times), "max": max(times), "runs": times}
        print(f"reaction to a new load: median {statistics.median(times):.2f} s, "
              f"at most {max(times):.2f} s ({args.reaction} times)", flush=True)
    for number in range(rounds + 1, args.runs + 1):
        for name, modes in args.modes.items():
            for mode in modes:
                folder = args.out / name
                folder.mkdir(exist_ok=True)
                result = run_once(scenarios[name], mode, probe, args,
                                  folder / f"{mode}-{number}.csv")
                runs[name][mode].append(result)
                print_run(name, mode, number, result)
                write_json(args.out / "summary.json",
                           {**summarize(runs, probe, args), **extra})
                time.sleep(args.cooldown)
    warn_if_disturbed(runs)


THROUGHPUT = {"cpu_units_per_s": "units/s", "files_per_s": "files/s"}


def throughput_key(result):
    return next((key for key in THROUGHPUT if key in result), None)


def throughput(result):
    """How much work the background load has done per second. None: there was no load."""
    return result.get(throughput_key(result))


def warn_if_disturbed(runs):
    """The load does the same work in every run of a mode. If its speed varies a lot, something else
    has used the CPUs, for example a program on the host of the virtual machine."""
    for name, modes in runs.items():
        for mode, done in modes.items():
            rates = [throughput(result) for result in done if throughput(result)]
            if rates and max(rates) - min(rates) > 0.1 * statistics.median(rates):
                print(f"warning: in {name}/{mode} the load was between {min(rates):.0f} and "
                      f"{max(rates):.0f} fast, so the machine was not quiet")


def summarize(runs, probe, args):
    summary = {"duration_s": args.duration, "warmup_s": args.warmup, "probe": probe, "scenarios": {}}
    for name, modes in runs.items():
        summary["scenarios"][name] = {
            mode: {"median": combine(done, statistics.median), "min": combine(done, min),
                   "max": combine(done, max), "runs": done}
            for mode, done in modes.items() if done}
    return summary


def parse_args(config):
    known, plans = config["scenarios"], config["plans"]
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--plan", help="a set of measurements, one of: " + ", ".join(plans))
    parser.add_argument("--scenario", default="loaded", help="one or more of: " + ", ".join(known))
    parser.add_argument("--modes", default="default,optimized",
                        help="one or more of: " + ", ".join(MODES))
    parser.add_argument("--reaction", type=int, default=0, metavar="N",
                        help="also measure N times how long a new load takes to be demoted")
    parser.add_argument("--runs", type=int, default=5, help="runs per scenario and mode (5)")
    parser.add_argument("--duration", type=int, default=60, help="seconds measured per run (60)")
    parser.add_argument("--warmup", type=int, default=5, help="seconds before that (5)")
    parser.add_argument("--cooldown", type=int, default=5, help="pause between two runs (5)")
    parser.add_argument("--seed", type=int, default=1, help="seed of the background load (1)")
    parser.add_argument("--host", default=os.environ.get("HR_BENCH_HOST"),
                        help="for a virtual machine: what it runs on, e.g. 'MacBook Pro, UTM'")
    parser.add_argument("--out", type=Path, help="results folder (bench/results/<date-time>)")
    parser.add_argument("--resume", action="store_true",
                        help="go on with the interrupted benchmark in the folder --out")
    args = parser.parse_args()
    if args.plan is not None:
        if args.plan not in plans:
            parser.error(f"unknown plan '{args.plan}'")
        for key, value in plans[args.plan].items():
            setattr(args, key, value)  # modes by scenario, runs, duration, cooldown, reaction
    else:
        args.modes = {name: args.modes.split(",") for name in args.scenario.split(",")}
    for name, modes in args.modes.items():
        if name not in known:
            parser.error(f"unknown scenario '{name}'")
        for mode in modes:
            if mode not in MODES:
                parser.error(f"unknown mode '{mode}'")
    if min(args.runs, args.duration) < 1 or min(args.warmup, args.cooldown, args.reaction) < 0:
        parser.error("--runs and --duration must be at least 1, pauses at least 0")
    if args.resume and (args.out is None or not (args.out / "summary.json").exists()):
        parser.error("--resume needs --out with the results so far")
    if args.out is None:
        args.out = ROOT / "bench" / "results" / datetime.now().strftime("%Y%m%d-%H%M%S")
    return args


def machine_record(args):
    """What goes into env.json. A benchmark that goes on must still be on the same machine."""
    machine = {**describe_machine(args.host), "command": " ".join(sys.argv)}
    if not args.resume:
        return machine
    first = read_json(args.out / "env.json")
    for key in ("kernel_build", "cpu_model", "cpus", "memory_mib", "clock_source"):
        if machine[key] != first[key]:
            raise BenchError(f"not the same machine as before: {key} is {machine[key]}")
    return {**first, "resumed": first.get("resumed", []) + [machine]}


def main():
    config = yaml.safe_load((ROOT / "bench" / "scenarios.yaml").read_text())
    args = parse_args(config)
    try:
        check_ready(args)
        machine = machine_record(args)
        so_far = results_so_far(config["probe"], args)
        args.out.mkdir(parents=True, exist_ok=args.resume)
        write_json(args.out / "env.json", machine)
        run_all(config["scenarios"], config["probe"], args, *so_far)
    except (BenchError, OSError, subprocess.SubprocessError) as error:
        print(f"run_bench: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nrun_bench: stopped; the runs finished so far are in summary.json", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
