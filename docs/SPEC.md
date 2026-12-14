# SchedPilot: Project Specification

## 1. Problem
Linux's default scheduler (EEVDF since kernel 6.6, previously CFS) gives every runnable task a
fair share of CPU based on its weight (nice value). It does not know which task the user is looking
at. When a heavy background job (a compile, a video encode, a big test suite) runs with the same
nice value as a video call or a text editor, the interactive app has to wait in the run queue behind
it, and the user sees stutter and input lag. Users can fix this by hand with `nice`, `chrt` or
`taskset`, but almost nobody does, and the right setting changes as workloads change.

## 2. Goal
Build a user-space daemon that detects workload types automatically and retunes scheduling parameters
live, so that **interactive latency under heavy load drops significantly while total background
throughput drops only a little**.

### Target results (to be measured, not assumed)
| Metric | Target |
|---|---|
| p99 wake-up latency of the interactive probe under load | at least 50% lower than default |
| Background throughput (work units per second) | no more than 10% lower than default |
| Daemon CPU overhead at 200 ms period | under 1% of one core |
| Reaction time: new batch job detected and demoted | under 2 s |

If a target is missed, report the real number and explain why in the report.

## 3. Scope
### In scope (must have)
- **F1 Sampler.** Every period (default 200 ms) read for each PID:
  `/proc/[pid]/stat` (state, utime, stime, nice, policy, processor, flags, ppid),
  `/proc/[pid]/schedstat` (on-CPU ns, run-queue wait ns, number of timeslices),
  `/proc/[pid]/status` (voluntary and nonvoluntary context switches), `/proc/[pid]/comm`.
  Also `/proc/stat` for total CPU and `/proc/pressure/cpu` (PSI) for system load.
- **F2 Classifier.** Per process compute:
  - CPU share in the last period;
  - average burst = delta on-CPU time / delta timeslices;
  - predicted burst `tau` with exponential averaging, `tau(n+1) = a*t(n) + (1-a)*tau(n)`, `a = 0.5`
    (Silberschatz Ch5, SJF burst prediction);
  - voluntary switch ratio = vol / (vol + nonvol) in the last period;
  - share of samples in state `D` (uninterruptible sleep, I/O wait).
  Classes: `INTERACTIVE`, `BATCH`, `IO_BOUND`, `IDLE`, plus a `FOREGROUND` flag.
  A class change needs **3 consecutive samples** (hysteresis) to stop flapping.
  Thresholds live in `config/schedpilot.conf`, not hard-coded.
- **F3 Foreground detection.** On X11, read `_NET_ACTIVE_WINDOW` and `_NET_WM_PID` (via a small
  helper or python-xlib in the GUI that passes the PID to the daemon). On Wayland, fall back to
  manual "mark as foreground" from the GUI. The foreground process and its children/threads are
  always treated as INTERACTIVE.
- **F4 Policy engine.** Apply with syscalls:
  | Class | nice (`setpriority`) | policy (`sched_setattr`) | affinity (`sched_setaffinity`) | cgroup v2 `cpu.weight` |
  |---|---|---|---|---|
  | FOREGROUND | -5 (full mode) or unchanged | SCHED_OTHER | all CPUs | 1000 |
  | INTERACTIVE | 0 | SCHED_OTHER | all CPUs | 400 |
  | IO_BOUND | 0 | SCHED_OTHER | all CPUs | 200 |
  | BATCH | +10 | SCHED_BATCH | all CPUs except the "reserved" core(s) | 50 |
  | IDLE | +19 | SCHED_IDLE | unchanged | 10 |
  The reserved core is the one the foreground app last ran on (field `processor`), only used when the
  machine has 4 or more CPUs. Save originals and restore on exit (see CLAUDE.md safety rules).
  cgroup groups live under `/sys/fs/cgroup/schedpilot.slice/{fg,interactive,io,batch,idle}`;
  processes are moved by writing their PID to `cgroup.procs`. If cgroup setup fails, keep working
  with nice/policy/affinity only and say so.
- **F5 Daemon** `schedpilotd`: multithreaded C (sampler, classifier+policy, IPC threads) with a
  bounded producer-consumer ring buffer guarded by a mutex and two condition variables (Ch6).
  Flags: `--dry-run`, `--period-ms N`, `--no-cgroup`, `--no-affinity`, `--dump`, `--json`,
  `--verbose`, `--config PATH`. Clean shutdown restores everything.
- **F6 IPC.** Daemon writes one JSON object per sample to stdout (pipe to the GUI) and reads simple
  line commands on stdin (`enable`, `disable`, `fg <pid>`, `period <ms>`, `quit`). Optional Unix
  socket at `/run/schedpilot.sock` for running headless.
- **F7 Measurement tools** (C, in `tools/`):
  - `latprobe`: an "interactive" stand-in. A thread wakes every 5 ms with
    `clock_nanosleep(TIMER_ABSTIME)`, records lateness (actual wake time minus target) with
    `clock_gettime(CLOCK_MONOTONIC)`, does 0.5 ms of work (simulated frame), writes a histogram/CSV.
  - `stressgen`: spawns N CPU-bound workers with `fork`+`execve`, each counts completed work units,
    parent collects results with `waitpid` and a `pipe`. Deterministic workload (fixed seed).
- **F8 Benchmark harness** `bench/run_bench.py`: runs the same scenario with optimizer OFF and ON,
  several runs each, writes CSVs and a summary (median, p95, p99, max latency; throughput).
  See `docs/BENCHMARKING.md`.
- **F9 GUI** (PyQt6 + pyqtgraph):
  - live process table: PID, name, class (colour-coded), nice, policy, CPU %, predicted burst, CPU;
  - toggle "Optimizer ON/OFF", "Dry run", period slider, right-click "Mark as foreground";
  - live latency graph from a running `latprobe` (rolling p99), with ON/OFF periods shaded;
  - "Benchmark" tab that loads a results folder and shows the before/after bar charts;
  - system panel: per-CPU load, PSI cpu `some avg10`, daemon mode (user/full), overhead.

### Out of scope
Kernel patches (except the sched_ext stretch), machine learning, GPU scheduling, power management,
Windows/macOS support, multi-user policy.

### Stretch goal (only after phases 0 to 8 are done)
**sched_ext scheduler** `scx_pilot` (BPF): a minimal kernel scheduler, loaded at runtime, that keeps
a BPF map of PID -> class filled by `schedpilotd`, and dispatches FOREGROUND/INTERACTIVE tasks from
a high-priority dispatch queue before BATCH tasks. Benchmarked with the same harness as a third
mode ("default vs user-space optimizer vs sched_ext"). Needs kernel >= 6.12; Ubuntu 25.04+ or a
mainline kernel.

## 4. Syscalls the project must use (and where)
| Syscall | Where |
|---|---|
| `open`/`openat`, `read`, `close`, `getdents64` (via `opendir`/`readdir`) | sampler, procfs and cgroupfs |
| `write` | cgroup files, IPC |
| `setpriority`, `getpriority` | policy engine, nice |
| `sched_setattr`, `sched_getattr` (via `syscall()`) | policy engine, SCHED_BATCH/SCHED_IDLE |
| `sched_setaffinity`, `sched_getaffinity` | policy engine, core reservation |
| `clock_gettime`, `clock_nanosleep` | sampler timing, latprobe |
| `fork`, `execve`, `waitpid`, `pipe`, `dup2`, `kill` | stressgen, GUI launching daemon |
| `sigaction` | clean shutdown and restore |
| `getrusage` | daemon overhead measurement |
| `mkdir` | cgroup creation |
| `bpf` (stretch) | sched_ext map updates |

## 5. Definition of done
- All acceptance criteria in `docs/PLAN.md` phases 0 to 8 ticked.
- `make && make test` pass on a clean Ubuntu 24.04 clone; `README.md` steps work as written.
- `bench/results/final/` holds the CSVs and figures used in README and report.
- 2 to 3 minute demo video recorded following `docs/DEMO_SCRIPT.md`.
- 3 to 4 page report written following `docs/REPORT_OUTLINE.md`.
