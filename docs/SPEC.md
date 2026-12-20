# Headroom: Project Specification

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
  `/proc/[pid]/stat` (state, utime, stime, nice, policy, processor, flags, ppid, num_threads,
  starttime; `comm` also comes from here), `/proc/[pid]/schedstat` (on-CPU ns, run-queue wait ns,
  number of timeslices), `/proc/[pid]/status` (voluntary and nonvoluntary context switches).
  Also `/proc/stat` for the load of each CPU and `/proc/pressure/cpu` (PSI) for system load, but only
  when somebody looks at them: the daemon's decisions do not need them.
  - **Whole process, not just the main thread.** `/proc/[pid]/schedstat` and the switch counts in
    `/proc/[pid]/status` describe only the main thread. For a process with more than one thread
    that used CPU since the last sample, the sampler reads `/proc/[pid]/task/[tid]/schedstat` for
    every thread (and `status` for the threads that ran) and sums them.
  - **Cost.** The overhead target (under 1% of one core) leaves **2 ms of daemon work per 200 ms
    tick**, which opening even one file per process would use up. So the sampler asks the CPU-time
    clock of every known process how long it has run (one `clock_gettime` on the clock from
    `clock_getcpuclockid`), and reads `stat`, `schedstat` and `status` only for new processes, for
    those that used at least 1% of a CPU since their last full reading, and for every process at
    least once in 10 s. A process that has been busy or asleep for 10 ticks in a row is looked at only
    on every second tick from then on. New processes are found by their PIDs: the kernel hands them
    out in increasing order, and `/proc/loadavg` shows the last one, so `/proc` is listed only once in
    10 s. Kernel threads are recognised once and not read again.
  - **Identity.** A process is identified by (pid, starttime), never by pid alone, so a recycled
    PID is never mistaken for the process the daemon changed.
- **F2 Classifier.** Per process, over the time `dt` since its last detailed reading, compute:
  - CPU share `cpu = d_run / dt` (fraction of one CPU; shown in the GUI, used for IDLE);
  - runnable share `runnable = (d_run + d_wait) / dt`: how much CPU the process *wanted*, running
    or waiting in the run queue (`wait` is field 2 of `schedstat`). A CPU hog that shares a core
    with another hog runs only ~50% of the time but is runnable ~100% of the time;
  - CPU burst `t = d_run / max(d_vol, 1)`: CPU time per **voluntary** switch, i.e. per block or
    sleep. This is the Ch5 CPU burst (the task runs until it waits for I/O or an event). A burst that
    has not ended within `dt` goes on in the next window, so the bursts of a demoted job stay long
    although it gets little CPU time (one period is the longest that counts). Time per timeslice is
    *not* used: under load EEVDF preempts every task every few ms, so per-slice bursts look short for
    CPU hogs and interactive tasks alike;
  - predicted burst `tau` with exponential averaging, `tau(n+1) = a*t(n) + (1-a)*tau(n)`, `a = 0.5`
    (Silberschatz Ch5, SJF burst prediction), updated only when the process ran, starting from its
    first measured burst;
  - voluntary switch ratio = vol / (vol + nonvol) over the same window;
  - share of the last 10 samples in state `D` (uninterruptible sleep, I/O wait).
  Classes: `INTERACTIVE`, `BATCH`, `IO_BOUND`, `IDLE`, plus a `FOREGROUND` flag. Rules and default
  thresholds are in ARCHITECTURE section 5 (BATCH = runnable > 60% and tau > 8 ms and
  vol ratio < 0.5).
  - **First label at once, hysteresis for changes.** A process gets its first class as soon as it
    has one window of data: after its second sample, or after its first if it was born since the
    last samples (its counters start at zero at `fork()`, so they are already deltas since birth).
    A process that has not paused yet is still in the first CPU burst that the daemon sees; as long as
    that is shorter than the BATCH threshold, it gets no class. After the first class, a class *change*
    needs **3 consecutive samples** (hysteresis) to stop flapping.
  - **Spawners.** Short jobs (one `cc1` per file in `make -j`) can finish before they are seen
    twice. When the first class of a newborn process is BATCH, its ancestors are credited, up to but
    not including the first one that is denied, in `spawner_never` (shells, terminal emulators,
    Python) or part of the foreground app. An ancestor credited at least
    3 times within 5 s becomes a *spawner*: it gets the BATCH row itself, so the children it forks
    from then on start demoted (nice, policy, affinity and cgroup are inherited across `fork()`,
    Ch3). Everything it has started gets that row as well: `gcc`, which stands between `make` and
    the compiler, only waits and would otherwise pass normal settings on. All of them are restored
    5 s after the last of the BATCH jobs has ended.
  Thresholds live in `config/headroom.conf`, not hard-coded.
- **F3 Foreground detection.** On X11, read `_NET_ACTIVE_WINDOW` and `_NET_WM_PID` (via a small
  helper or python-xlib in the GUI that passes the PID to the daemon). On Wayland, fall back to
  manual "mark as foreground" from the GUI. The foreground process, all its threads and its helper
  processes are always treated as INTERACTIVE. Helpers are its descendants, for example the processes
  that draw a browser's pages, but not what was started through a shell: a compiler that runs in the
  active terminal is background work. Shells and terminals are the names in `spawner_never`.
- **F4 Policy engine.** Only the foreground app and batch jobs are changed. Every other process keeps
  the settings that it has. "Own" is what a process had before the daemon touched it.
  | Class | nice (`setpriority`) | policy (`sched_setattr`) | affinity (`sched_setaffinity`) | cgroup v2 `cpu.weight` |
  |---|---|---|---|---|
  | FOREGROUND | own - 5 (full mode only) | own | own | stays in its own cgroup |
  | BATCH | own + 10 | SCHED_BATCH | own (without the reserved core with `--reserve-core`) | moves to `/headroom`, weight 10 |
  | INTERACTIVE, IO_BOUND, IDLE, no class yet | own | own | own | stays in its own cgroup |
  - **Relative to the own value.** A process that its user has started with `nice -n 5` goes to 15. So
    processes, and the threads of one program, keep their order among each other.
  - **IDLE is a label only.** A process under 1% CPU frees no CPU when demoted, and demoting
    mostly-idle desktop processes (display server, compositor, audio server) makes them stall when
    they wake under load.
  - **One cgroup, for batch jobs only.** `nice` ranks processes only within one cgroup, and every login
    session has a cgroup of its own. `/sys/fs/cgroup/headroom` collects the batch jobs of all sessions,
    and its weight of 10 counts against the 100 that other cgroups have. Moving the interactive
    processes into groups as well was tried and brought nothing (PROGRESS.md, Phase 4). It would also
    do harm: systemd ends a login session when its cgroup is empty.
    Only processes from `/user.slice` and from the root cgroup are moved. A system service keeps its
    cgroup, because its limits belong to it; it only gets the nice value and SCHED_BATCH.
  - **Core reservation is off by default** (`--reserve-core` or `reserve_core = 1` turns it on).
    The reserved core is the one the foreground app last ran on (field `processor`), re-picked at
    most every 5 s, and only used when the machine has 4 or more CPUs. Taking 1 of N CPUs away from
    CPU-bound work costs up to 1/N of its throughput (25% on 4 CPUs), which breaks the 10% target,
    so it is measured as an ablation, not used in the headline mode.
  - **Every thread.** `setpriority`, `sched_setattr` and `sched_setaffinity` act on one thread
    (TID). The engine goes through `/proc/[pid]/task/` until a pass finds nothing left to change. From
    then on new threads inherit the new settings (Ch4). A cgroup move (`cgroup.procs`) moves all
    threads of the process at once.
  - **Never touched:** PID 1, kernel threads, the daemon itself and its ancestors (the shell,
    sudo/pkexec and GUI that started it), the GUI, any thread under SCHED_FIFO, SCHED_RR,
    SCHED_DEADLINE or SCHED_IDLE, and the deny list in `config/headroom.conf`. The default deny list
    covers the display server, window manager, desktop shell and panel, audio server, systemd, D-Bus,
    polkit and sshd (e.g. `Xorg`, `xfwm4`, `xfce4-panel`, `gnome-shell`, `pipewire*`, `wireplumber`,
    `systemd*`, `dbus-*`, `polkitd`, `sshd`). One exception: if such a process has inherited changes
    from a batch job that started it, those are taken back.
  - **Save and restore.** The settings of every thread are written to the state file (F5) before the
    first change, and restored on exit, on SIGINT, SIGTERM, SIGHUP and SIGQUIT, and when the optimizer
    is switched off (see CLAUDE.md safety rules). A process forked by a changed process starts with the
    changed settings, so its own ones are worked out from those of its parent.
    Only what the daemon has set is taken back. If the user has chosen another value in the meantime,
    for example with `renice`, that value stays.
  - **If a cgroup is gone.** systemd deletes the cgroup of an app once it is empty, and a cgroup that
    has others below it takes no processes (cgroup v2 "no internal processes" rule). Then the process
    goes to the root cgroup on restore, and the daemon logs it. If cgroup setup fails, the daemon keeps
    working with nice/policy/affinity only and says so.
- **F5 Daemon** `headroomd`: multithreaded C (sampler, classifier+policy, IPC threads) with a
  bounded producer-consumer ring buffer guarded by a mutex and two condition variables (Ch6).
  Flags: `--dry-run`, `--period-ms N`, `--no-cgroup`, `--reserve-core`, `--fg PID`, `--dump`,
  `--json`, `--disabled`, `--verbose`, `--config PATH`, `--restore`. Clean shutdown restores everything.
  - Only one instance runs at a time (`flock` on a lock file next to the state file). In user mode the
    daemon also refuses to start while one runs as root: each would take the changes of the other for
    the own settings of the processes.
  - While running, the daemon keeps its table of saved originals in a state file
    (`/run/headroom/state`, or `$XDG_RUNTIME_DIR/headroom/state` in user mode), rewritten
    atomically (write a temp file, then `rename`) whenever it changes. After a crash or `kill -9`,
    `headroomd --restore` reads it and undoes every change whose (pid, starttime) still matches. After
    that it empties the `headroom` cgroup, which can hold children that were forked in the last moment.
    A normal start that finds a leftover state file runs this restore first.
- **F6 IPC.** With `--json` the daemon writes one JSON object per sample to stdout (pipe to the GUI) and
  reads simple line commands from stdin (`enable`, `disable`, `dryrun on|off`, `fg <pid>`,
  `period <ms>`, `quit`). A GUI that hangs does not stop the daemon, and when the GUI ends or crashes,
  the daemon cleans up and ends. The Unix socket from the first plan was optional and is left out.
- **F7 Measurement tools** (C, in `tools/`):
  - `latprobe`: an "interactive" stand-in. Its main thread (it has no other threads, so the
    per-process `/proc` counters describe it exactly) wakes every 5 ms with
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
  - live latency graph from a running `latprobe` (rolling p99), with ON/OFF periods shaded; the
    probe writes its CSV to `bench/results/live-<timestamp>/`, so live numbers also come from a CSV;
  - "Benchmark" tab that loads a results folder and shows the before/after bar charts;
  - system panel: per-CPU load, PSI cpu `some avg10`, daemon mode (user/full), overhead.
  - Added on 2026-12-19 at the team's request: the same as a **web page**, for the presentation.
    A bridge (`gui/headroom_web`, Python standard library plus QtCore) runs the GUI's classes without a
    window and serves the page, Server-Sent Events and JSON requests on 127.0.0.1 only
    (docs/WEB_API.md). The page itself is one HTML file without external resources.

### Out of scope
Kernel patches (except the sched_ext stretch), machine learning, GPU scheduling, power management,
Windows/macOS support, multi-user policy.

### Stretch goal (only after phases 0 to 8 are done)
**sched_ext scheduler** `scx_pilot` (BPF): a minimal kernel scheduler, loaded at runtime, that keeps
a BPF map of PID -> class filled by `headroomd`, and dispatches FOREGROUND/INTERACTIVE tasks from
a high-priority dispatch queue before BATCH tasks. Benchmarked with the same harness as a third
mode ("default vs user-space optimizer vs sched_ext"). Needs kernel >= 6.12: Ubuntu 24.04 with its
HWE kernel has it, the original 6.8 kernel does not.

## 4. Syscalls the project must use (and where)
| Syscall | Where |
|---|---|
| `open`/`openat`, `read`/`pread`, `close`, `getdents64` (via `readdir`) | sampler, procfs and cgroupfs |
| `write` | cgroup files, state file, IPC |
| `setpriority` | policy engine, nice |
| `sched_setattr`, `sched_getattr` (via `syscall()`, wrapped as `hr_sched_setattr`/`hr_sched_getattr`) | policy engine, SCHED_BATCH, saving and restoring policies |
| `sched_setaffinity`, `sched_getaffinity` | policy engine, saving affinity, core reservation (optional) |
| `capget` | is the daemon allowed to raise priorities (full mode)? |
| `clock_gettime`, `clock_nanosleep` | sampler timing, CPU-time clocks of other processes, latprobe |
| `fork`, `execve`, `waitpid`, `pipe`, `dup2`, `kill` | stressgen, GUI launching daemon |
| `sigaction`, `rt_sigprocmask`, `rt_sigsuspend` | clean shutdown and restore |
| `clone3`, `futex` (through pthreads) | daemon threads; their mutex and condition variables |
| `fcntl`, `ioctl` | size and fill level of the pipe to the GUI |
| `getrusage` | daemon overhead measurement |
| `mkdir`, `rmdir` | cgroup creation and teardown |
| `flock` | single daemon instance |
| `rename`, `unlink` | atomic state file for `--restore` |
| `bpf` (stretch) | sched_ext map updates |

## 5. Definition of done
- All acceptance criteria in `docs/PLAN.md` phases 0 to 8 ticked.
- `make && make test` pass on a clean Ubuntu 24.04 clone; `README.md` steps work as written.
- `bench/results/final/` holds the CSVs and figures used in README and report.
- 2 to 3 minute demo video recorded following `docs/DEMO_SCRIPT.md`.
- 3 to 4 page report written following `docs/REPORT_OUTLINE.md`.
