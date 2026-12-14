# CLAUDE.md: SchedPilot (CSE323 OS project)

You are helping build **SchedPilot**, an adaptive, workload-aware CPU scheduler optimizer for Linux.
It is a graded university Operating Systems project (CSE323). Read this file fully at the start of
every session, then read `docs/PROGRESS.md` to see where work stopped.

## What the project is (one paragraph)
A user-space daemon written in C samples every process from procfs, classifies each one as
INTERACTIVE, BATCH, IO_BOUND or IDLE (using exponential averaging of CPU bursts, as in SJF
prediction from Silberschatz Ch5), and retunes scheduling live with real syscalls
(`setpriority`, `sched_setattr`, `sched_setaffinity`, cgroup v2 `cpu.weight`) so the foreground
app stays responsive while heavy background jobs run. A PyQt6 GUI shows the live process table
and a "default OS vs optimized" latency graph. A benchmark harness proves the gain with numbers.

## Source of truth (read before coding)
| File | What it holds |
|---|---|
| `docs/SPEC.md` | Requirements, scope, metrics, what "done" means |
| `docs/ARCHITECTURE.md` | Components, data flow, threads, IPC protocol, file layout |
| `docs/PLAN.md` | Phases with tasks and acceptance criteria. Work one phase at a time |
| `docs/BENCHMARKING.md` | How the before/after numbers are produced. Never fake numbers |
| `docs/PROGRESS.md` | Running log. Update it at the end of every phase or session |

If a doc and the code disagree, stop and ask me which one is right. Do not silently change the design.

## Course requirements this project must satisfy (never drop any)
1. Uses **real Linux syscalls** (not a simulation). List each syscall used in README and report.
2. Applies **core OS concepts**: processes/PCB (Ch3), threads (Ch4), CPU scheduling (Ch5),
   synchronization (Ch6: mutex, condition variable, producer-consumer buffer), multicore affinity.
3. Main objective is **optimizing** something in a modern OS, proved with measured before/after numbers.
4. Has a **GUI**.
5. Results must be reproducible from scripts in `bench/`.
6. Must be original work. Do not copy code from existing schedulers (ananicy, auto-cpufreq,
   System76 scheduler, scx examples) beyond small cited snippets. Cite any reference in comments.

## Tech stack (fixed, do not change without asking)
- Target OS: **Ubuntu 24.04 LTS, native or VM with at least 4 vCPUs**, kernel 6.x, cgroup v2.
  Not Docker, not WSL (cgroups and scheduling behave differently there).
- **The developer works on a Mac**, so the target usually runs as an Ubuntu VM (UTM, VMware Fusion
  or Parallels). On Apple Silicon the VM is **ARM64 (aarch64)**; on Intel Macs it is amd64.
  All code must build and run on **both aarch64 and x86_64**:
  - no `-march=native`, no x86 intrinsics, no `rdtsc`, no inline asm; time only with `clock_gettime`;
  - never hard-code syscall numbers: use `SYS_*` from `<sys/syscall.h>` (numbers differ per arch);
  - `struct sp_sched_attr` (our copy of the kernel's `struct sched_attr`) has the same layout on
    both, but check `sizeof == 56` with a static assert;
  - only use apt/pip packages that exist for arm64 (check with `apt-cache policy <pkg>`);
  - in a VM there is usually no `cpupower`/frequency governor; scripts must skip it gracefully;
  - `scripts/check_env.sh` must print `uname -m` and `systemd-detect-virt`, and benchmark
    results must record them in `env.json`.
- Core: **C11**, gcc, GNU Make, `-Wall -Wextra -Werror -O2 -g`, pthreads. No C++.
- Benchmarks and plots: Python 3.12, matplotlib, pandas.
- GUI: Python 3.12, **PyQt6 + pyqtgraph**. GUI only talks to the daemon over its IPC; it never
  calls scheduling syscalls itself.
- Tests: plain C test binaries run by `make test` (no external framework); `pytest` for Python.
- Stretch only: sched_ext (BPF) in `scx/`, needs kernel >= 6.12 with `CONFIG_SCHED_CLASS_EXT`.

## Hard rules
- **Safety first.** The daemon changes real process priorities. It must:
  - record each process's original nice, policy and affinity before touching it, and restore them
    on exit, on SIGINT/SIGTERM, and when the optimizer is switched off;
  - never touch PID 1, kernel threads (`PF_KTHREAD` flag in `/proc/[pid]/stat` field 9, or parent
    PID 2), itself, its GUI, or anything on the deny list in `config/schedpilot.conf`;
  - support `--dry-run` that logs what it would do without calling any setter syscall;
  - never raise a process to a real-time policy (SCHED_FIFO/SCHED_RR). Ever.
- **Check every syscall return value.** On error, log `errno` with `strerror` and continue with the
  next process (processes exit all the time; `ESRCH` is normal, not fatal).
- `sched_setattr`/`sched_getattr` have no wrapper in Ubuntu 24.04's glibc: call them through
  `syscall(SYS_sched_setattr, ...)` with our own `struct sp_sched_attr` and
  `sp_sched_setattr`/`sp_sched_getattr` wrappers in `include/sp_sched_attr.h` (prefixed because
  glibc >= 2.41 defines its own `struct sched_attr` and `sched_setattr`).
- Privilege-aware: run without root in "user mode" (can only lower priority of own processes),
  with root (or CAP_SYS_NICE) in "full mode". Detect and report which mode is active.
- No busy loops. The sampler uses `clock_nanosleep` with an absolute deadline (`TIMER_ABSTIME`).
- Daemon CPU overhead must stay under 1% of one core at the default 200 ms sample period.
  Measure it and report it.
- **Never invent benchmark results.** Every number in README, report or GUI must come from a CSV in
  `bench/results/`. If a result is bad, report it honestly and propose a fix.
- Keep functions short, comment the OS concept a piece of code implements, e.g.
  `/* Ch5: exponential average tau(n+1) = a*t(n) + (1-a)*tau(n) */`. The professor will read the code.

## Workflow for every task
1. Read `docs/PROGRESS.md` and the current phase in `docs/PLAN.md`.
2. Say in 3 to 6 bullets what you will do, then do it. For anything that changes the design, ask first.
3. Write or update tests with the code. Run `make && make test` (and `pytest` if Python changed)
   before saying a task is done. Show me the command output summary.
4. Commit with a clear message: `phase-N: <what changed>`. Small commits, one concern each.
5. At the end of a phase: tick the phase's acceptance criteria in `docs/PLAN.md`, append a dated
   entry to `docs/PROGRESS.md` (what was done, what is left, problems hit and how they were solved;
   these become the "challenges and solutions" section of the report).

## Commands
```bash
make                 # build daemon, tools and tests into build/
make test            # run C unit tests
sudo ./build/schedpilotd --dry-run --verbose   # run daemon without changing anything
sudo ./build/schedpilotd                       # run daemon for real (full mode)
./build/schedpilotd --dump                     # one-shot process table, no root needed
python3 bench/run_bench.py --runs 5 --duration 60    # A/B benchmark, writes bench/results/
python3 bench/plot.py bench/results/<run-id>         # make figures for README and report
python3 -m schedpilot_gui                            # GUI (from gui/)
```

## Things to avoid
- Do not add features not in SPEC.md without asking (no ML models, no web server, no database).
- Do not "fix" a flaky benchmark by changing the workload to favour our result.
- Do not reformat files you are not changing.
- Do not write placeholder code marked as done. If something is a stub, say so in PROGRESS.md.
