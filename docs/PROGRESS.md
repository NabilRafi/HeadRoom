# Headroom: Progress Log

Claude Code appends an entry at the end of every phase or session. Newest at the bottom.
These "Problems and fixes" notes become the "Challenges and solutions" part of the report.

## Template
### YYYY-MM-DD: Phase N, <title>
- Done:
- Not done / stubs:
- Numbers measured (with CSV path):
- Problems and fixes:
- Next step:

---

### 2026-12-14: Kickoff, design review (before Phase 0)
- Done: read CLAUDE.md and every doc; reviewed the design against Ubuntu 24.04 and kernel
  behaviour; applied the 8 agreed changes to SPEC, ARCHITECTURE and PLAN, plus one-line consistency
  fixes in CLAUDE.md, BENCHMARKING.md, README_TEMPLATE.md and DEMO_SCRIPT.md. Git repo created; the
  first commit is the kit exactly as delivered, so `git diff` against it shows every design change.
- Not done / stubs: no code yet.
- Numbers measured (with CSV path): none yet.
- Problems and fixes (design review; material for "Challenges and solutions"):
  1. The BATCH rule could never fire in the "loaded" scenario. With 2 x nCPU hogs each hog runs
     ~50% of the time (rule wanted > 60%), and EEVDF preempts it every few ms, so on-CPU time per
     timeslice is ~3 ms (rule wanted > 8 ms). Fix: burst = CPU time per *voluntary* switch (the
     Ch5 CPU burst) and runnable share = (run + run-queue wait) / dt.
  2. `/proc/[pid]/schedstat` and the switch counts in `status` cover only the main thread, and
     `setpriority`/`sched_setattr`/`sched_setaffinity` change one thread. A multithreaded latprobe
     would have looked IDLE and been demoted. Fix: sum over `task/*`, apply to every TID, keep
     latprobe single-threaded.
  3. Reserving a core costs up to 1/N of batch throughput (25% on 4 CPUs) against a 10% target.
     Fix: off by default, measured as an ablation.
  4. IDLE demotion (nice 19 + SCHED_IDLE) freed no CPU and could stall the X server, window manager
     or audio server when they wake under load. Fix: IDLE is a label only; default deny list;
     threads already on a real-time policy are never touched.
  5. cgroup moves fight systemd: an emptied scope's cgroup is deleted, and parent slices refuse
     processes ("no internal processes"). Fix: `/sys/fs/cgroup/headroom`, restore falls back to
     the root cgroup with a log line, tested in `verify_restore.sh`.
  6. Short jobs (`cc1` in `make -j`) finished before they could be classified. Fix: the first
     label is given at once (newborns are judged on their counters since `fork()`), and
     "spawner" parents get the BATCH row so their children inherit it through `fork()`.
  7. The overhead target (< 1% = 2 ms per 200 ms tick) contradicted Phase 1's 15 ms per sample.
     Fix: incremental reads (`status` only for processes that ran), 2 ms steady-state target.
  8. glibc >= 2.41 defines `struct sched_attr` (clash) -> `struct hr_sched_attr`; `--fg PID` in
     Phase 3 because stdin commands only arrive in Phase 5; the live demo writes its CSV under
     `bench/results/`; crash recovery with a state file and `--restore`.
  - Environment: the host Mac is an Intel i5-5257U (2 cores / 4 threads) with 8 GB RAM, so the VM
    gets 4 vCPUs (every host thread, shared with macOS) and ~4 GB; Xubuntu 24.04 was chosen for its
    lower RAM use and X11 by default. Benchmarks will be noisier than on bare metal: alternate A/B
    runs and report medians.
- Open questions:
  - SPEC F3 boosts the foreground process *and its children*. If the focused window is a terminal,
    a compile started from it would be boosted too. Proposal: descendants keep the boost only
    while they are not BATCH by their own behaviour.
  - Phase 4: moving every INTERACTIVE process out of its systemd scope touches most of the desktop;
    consider moving only the processes whose group actually matters.
- Next step: Phase 0 (environment scripts, Makefile, skeleton).

### 2026-12-14: Phase 0, environment and skeleton (in progress: waiting for the VM)
- Done (written, **not yet run on Linux**, so no PLAN box is ticked):
  - `scripts/check_env.sh`: OK/WARN/FAIL report of distro, kernel (EEVDF or not), arch, virt,
    CPUs, RAM, cgroup v2 + `cpu`, schedstat actually counting, PSI, X11 session (via logind),
    sched_ext, CPU governor, tools and privilege; exit status 1 on a missing must-have.
  - `scripts/install_deps.sh` + `requirements.txt`: apt packages, `.venv` with
    `--system-site-packages`, import check.
  - `Makefile` (`all`, `test`, `clean`, `format`, `format-check`; `-std=c11 -O2 -g -Wall -Wextra
    -Werror -Wshadow -Wstrict-prototypes -D_GNU_SOURCE`), `.clang-format`, `.gitignore`, MIT
    `LICENSE`.
  - C skeleton per ARCHITECTURE: `include/hr_types.h` (section 3 types), `include/hr_sched_attr.h`
    (struct + 56-byte static assert), 11 empty daemon modules, `daemon/main.c` (`--help`,
    `--version`), tool stubs.
  - First real test, `tests/test_sched_attr.c`: our struct against `<linux/sched/types.h>` field
    by field, plus a read-only `sched_getattr` round trip on the running kernel.
  - `scripts/vm.sh`: edit on the Mac, build and test in the VM over SSH (bash 3.2 / rsync 2.6.9).
  - Project renamed from SchedPilot to **Headroom** (the user's choice; the repo name follows):
    daemon `headroomd`, GUI package `headroom_gui`, `config/headroom.conf`, cgroups under
    `/sys/fs/cgroup/headroom`, state in `/run/headroom/`, C prefix `sp_` -> `hr_`, VM alias
    `headroom-vm`. Commits before the rename, and the kit files kept outside git, still say
    SchedPilot.
- Checked on the Mac only (not the acceptance test): `bash -n` on all scripts; Apple clang
  `-fsyntax-only` with the project's warning flags on `daemon/` and `tools/` (the static assert
  holds on x86_64); `check_env.sh` refuses macOS with exit 1; `vm.sh` usage and failure paths.
- Not done / stubs: every daemon module except `main.c` is an empty skeleton (Phases 1 to 5);
  `latprobe` and `stressgen` are stubs (Phase 2); `make format` not run yet (clang-format lives in
  the VM).
- Numbers measured (with CSV path): none.
- Problems and fixes:
  - No Linux on the host Mac: `scripts/vm.sh` keeps editing on the Mac and runs builds in the VM.
  - `check_env.sh` runs over SSH, where the session type is a tty: it asks logind (`loginctl`)
    for graphical sessions instead of reading `XDG_SESSION_TYPE`.
  - "schedstat exists" is not enough: the file reads `0 0 0` when the kernel collects no scheduler
    statistics, so `check_env.sh` requires a non-zero timeslice count.
  - `<linux/sched/types.h>` and `<sched.h>` can clash, so `test_sched_attr.c` avoids `<sched.h>`
    and calls `SYS_sched_getscheduler` directly.
- Next step: user creates the empty GitHub repo `NabilRafi/headroom` and pushes once; VM set up
  with SSH -> `scripts/vm.sh run scripts/check_env.sh` -> `scripts/install_deps.sh` in the VM
  (needs sudo) -> `make && make test` -> `make format` -> fresh-clone acceptance test -> tick
  Phase 0.

### 2026-12-16: Phase 0 complete, verified on Linux
- Done:
  - The VM works: Xubuntu 24.04.5 in UTM, 4 vCPUs, 3 GB RAM, X11 desktop, kernel 7.0.0-44
    (Ubuntu's HWE kernel). The Mac reaches it as `headroom-vm` with an SSH key, and sudo needs no
    password there (VM only).
  - `check_env.sh` finds every must-have. The only warning left is the missing CPU governor, which
    is normal in a VM.
  - `install_deps.sh` runs to the end after one fix (problem 3): apt packages, `.venv`, import
    check. A pyqtgraph plot also draws off screen in the VM.
  - First Linux build without warnings. `test_sched_attr`: 29/29 checks, also under valgrind. The
    first `make format` only realigned comments in `hr_types.h`.
  - Acceptance test passed on a fresh clone of `2c208d1` in the VM; Phase 0 is ticked in PLAN.md.
- Not done / stubs (unchanged): every daemon module except `main.c` (Phases 1 to 5), `latprobe` and
  `stressgen` (Phase 2).
- Numbers measured (with CSV path): none for the report. The `nice` check below was a one-off
  without a CSV; repeat it properly in Phase 2 if the report is to use it.
- Problems and fixes:
  1. The VM kept "forgetting" its setup and had no password. It was running the installer's live
     session and nothing had been installed (the virtual disk was still 193 KB). Fix: a real
     install, then detach the ISO, because UTM starts from it before the disk.
  2. The rename had missed `build/libsp.a` (no underscore after `sp`). Fixed; a wider search finds
     no other leftovers.
  3. `install_deps.sh` failed at its import check: pyqtgraph imports `PyQt6.uic`, which Ubuntu ships
     in `pyqt6-dev-tools`, not in `python3-pyqt6`. Fix: that package is in the list now (it is
     architecture-independent, so arm64 is fine too).
  4. The VM froze. The 8 GB Mac had run out of memory (4 GB VM, Chrome, Word and VS Code; load
     average above 100), so the VM hardly got to run. Fix: the VM has 3 GB now, which is enough
     (Xubuntu uses about 1 GB when idle). Benchmarks still need a quiet host: close other apps
     first.
- Findings that affect later phases:
  1. **`nice` only ranks processes inside the same CPU cgroup.** Every login session is its own
     group here (`session-*.scope`, weight 100). Two busy loops on one CPU, nice 0 against nice 19,
     got 98.5% / 1.5% in the same session, but 49.8% / 50.2% in two sessions. Apps started from the
     Xfce desktop share one group (`session-c1.scope`); anything started over SSH gets its own.
     - Phase 2: `run_bench.py` must start the probe and the load in the same session and record
       their cgroups in `env.json`. Otherwise the two groups split the CPU by weight, and the
       baseline measures that instead of the problem we solve.
     - Phase 4: user mode has no cgroups, so its `nice` changes do nothing across sessions. Only
       full mode's `cpu.weight` can change that split.
  2. The kernel is 7.0 while the project rules say 6.x. EEVDF, cgroup v2 and `sched_ext` are there.
     It runs with lazy preemption and a 1000 Hz tick; both can affect wake-up latency, so
     `env.json` should record them. Open question for the user: update the docs or change kernel?
- Next step: Phase 1 (procfs sampler).

### 2026-12-16: Phase 1, procfs sampler
- Done:
  - `procparse.c`: parsers for `stat`, `schedstat`, `status`, `/proc/stat`, PSI and `loadavg`, tested
    with files captured in the VM and with broken input.
  - `procread.c`: reads one process with all its threads. `sampler.c`: decides every tick what is
    worth reading and builds the snapshot. `sampler_wait()` keeps the period with
    `clock_nanosleep(TIMER_ABSTIME)`.
  - `headroomd --dump [--json]`: one snapshot of all processes, no root needed.
  - Tests: 5 C programs (853 checks) and 5 pytest tests. They pass under ASan, UBSan and valgrind, also
    while 10,000 processes start and exit. `tests/test_dump.py` compares nice, policy, CPU and CPU
    time of every process with `ps`.
  - `tests/perf_sampler.c` measures what a tick costs. `check_env.sh` now checks the clock source.
  - The kernel question from Phase 0 is settled: the project targets kernel 6.6 or newer.
- Not done / stubs: classifier, policy engine, threads and IPC stream (Phases 3 to 5); `latprobe` and
  `stressgen` (Phase 2).
- Numbers measured (CSV, environment and commit in `bench/results/phase1-sampler/`; CPU time of the
  sampler, 60 s each, period 200 ms):

  | Situation | Steady tick, mean | Steady tick, median | Share of one CPU (mean) | First full reading, median |
  |---|---|---|---|---|
  | desktop idle, 300 PIDs | 1.32 ms | 0.85 ms | 0.66% | 32 ms |
  | 8 busy processes, 199 PIDs | 2.31 ms | 1.17 ms | 1.16% | 35 ms |

  - Target met: steady state under 2 ms with about 300 PIDs.
  - **Target missed: the first full reading takes 32 ms, not 15 ms.** It reads about 1000 files, and it
    happens once, when the daemon starts.
  - **To watch:** under load the mean is above the 1% limit for the whole daemon. 41 of the 300 ticks
    cost more than 3 times the median and make up 51% of the time; the others average 1.32 ms.
    Problem 3 explains why. Measure again with the complete daemon (Phase 5). If it is still too
    much, read processes that keep doing the same only on every second tick.
- Problems and fixes:
  1. Reading the clock took 32 us, and the idle VM used more than a whole CPU of the Mac. At every
     boot the kernel failed to calibrate the TSC and fell back to `acpi_pm`, which asks the
     hypervisor for every reading. Fix: tell the kernel the TSC frequency in the boot options
     (docs/BENCHMARKING.md, "Clock"). A reading now takes 0.06 us, and the idle VM uses 2 to 5% of a CPU.
  2. Opening one file per process used up the whole budget: the first version cost 2.5 ms per tick with
     300 PIDs (one-off measurement, no CSV). Fix, in three steps: ask the CPU-time clock of each
     process whether it ran; find new processes through their PIDs instead of listing `/proc`; keep the
     files of busy processes open.
  3. Single ticks were charged up to 70 ms of CPU time for reading 13 processes. Check: 8 processes
     repeated a fixed 0.3 ms calculation and timed each piece with their own CPU clock. 1% of the pieces
     took over 1 ms longer, up to 32 ms, and that was 10 to 13% of all the CPU time charged (one-off, no
     CSV). macOS takes the CPU away from the VM, and Linux cannot see it: "steal" in `/proc/stat` stays 0.
     No fix inside the VM. Consequence for Phase 2: medians over several alternating runs, never one mean.
  4. The Mac runs at 41% of its speed (`CPU_Speed_Limit`, constant in every reading), probably
     because its battery has failed. Both modes suffer equally, but every cost above is larger than on a
     healthy machine.
  5. The measuring tool itself was unfair at first: its busy processes made a system call in every
     loop, which slowed down all system calls, including the sampler's. They only compute now.
  6. A PID can get a new owner between two ticks. A process is identified by (pid, starttime), and a file
     that stays open fails with ESRCH once its process has exited.
- Next step: Phase 2 (latprobe, stressgen, first benchmark, baseline).

### 2026-12-16: Phase 2, measurement tools and baseline
- Done:
  - `latprobe`: a frame every 5 ms with 0.5 ms of work. For each frame it writes the lateness, the time in
    the run queue and the response time to a CSV. Every planned frame counts, also those that were due
    while an earlier one was late.
  - `stressgen`: CPU-bound or mixed load with `fork`, `execve`, `pipe`, `dup2` and `waitpid`; the same work
    on every run (fixed seed, checksums compared).
  - `bench/run_bench.py`: runs the scenarios of `bench/scenarios.yaml`, changes the mode after every run,
    keeps every raw CSV and writes `summary.json` and `env.json`.
  - 16 pytest tests for the three. ASan and valgrind are clean.
- Not done / stubs: the mode `optimized` and the ablations need the policy engine (Phases 4 to 6).
- Numbers measured (`bench/results/phase2-baseline/`, commit 328512c, 3 runs of 30 s per mode, medians;
  p99 with the smallest and the largest run):

  | Scenario | Mode | Lateness p50 | p95 | p99 | Run-queue wait p99 | Late frames | Throughput |
  |---|---|---|---|---|---|---|---|
  | idle | default | 1.5 ms | 2.2 ms | 6.0 ms (3.0 to 7.0) | 0.18 ms | 1.1% | |
  | idle | floor | 1.5 ms | 2.5 ms | 2.9 ms (2.5 to 3.1) | 0.10 ms | 0.4% | |
  | loaded | default | 4.0 ms | 17.2 ms | **43.1 ms** (26.7 to 61.3) | 12.20 ms | 41.0% | 3312 units/s |
  | loaded | floor | 3.0 ms | 9.6 ms | 17.0 ms (15.7 to 107.2) | 0.16 ms | 29.8% | 3230 units/s |
  | loaded-spare | default | 1.6 ms | 9.8 ms | 17.0 ms (14.1 to 43.2) | 10.04 ms | 13.2% | 2484 units/s |
  | loaded-spare | floor | 1.0 ms | 5.7 ms | 11.3 ms (10.4 to 28.1) | 0.12 ms | 6.3% | 2405 units/s |

  - Accepted: under load the probe is 7 times as late as on the idle system. That is the problem to solve.
  - **What can be won:** in the mode `floor` no scheduler can do better, and 17 ms are left of 43 ms. So at
    most 61% of the p99 lateness can go away on this machine; the target is 50%. The rest comes from late
    timers and from macOS, which takes the CPU away.
  - These numbers are not for the report: the Mac was not quiet (browser, chat and music open). The official
    runs come in Phase 6.
- Problems and fixes:
  1. `latprobe` fell 3.6 s behind under load. When it was late, it still asked for a sleep until a time in
     the past, and in this VM such a call costs 1 to 3 ms. It only sleeps now if the time is still to come.
  2. Single runs differ by a factor of 2 and more (p99 of `loaded`: 27 to 61 ms) because of the host.
     So: medians, alternating modes, and the reference mode `floor`, which shows what is left for a
     scheduler to improve.
  3. The first baseline was thrown away: something was compiled on the Mac while it ran. Nothing else runs on
     the host during a measurement now.
  4. The workers showed up as `exe` in the process list, because they were started through
     `/proc/self/exe`. They are started by their real path now.
- Decided before the optimizer existed, so that it cannot be tuned to look good (docs/BENCHMARKING.md):
  headline = p99 lateness in `loaded`; the run-queue wait as second metric, because it is the part that the
  scheduler decides; `loaded-spare`, always shown next to `loaded`; the mode `floor`.
- Next step: Phase 3 (classifier and foreground detection).

### 2026-12-16: Phase 3, classifier and foreground detection
- Done:
  - `config.c` + `config/headroom.conf`: all thresholds and process lists, with built-in defaults that a
    test compares with the file. `proctable.c`: what the daemon remembers, keyed by (pid, starttime).
  - `classifier.c`: burst prediction with an exponential average (Ch5), the class rules, first class at
    once, changes after 3 equal samples, spawners, helpers of the foreground app, protected processes. It
    makes no system calls on other processes, so it is tested with made-up samples (529 checks).
  - `headroomd --dry-run --verbose` reports every change of a class with the numbers behind it. `--dump`
    shows the classes. `--fg PID` marks the foreground process by hand.
  - `fg_detect.py` and `tools/fgwatch.py`: the PID of the active window on X11. Tested on the VM's desktop:
    it reported the right process each time a program was opened or closed.
  - 4 pytest tests with real processes: load, probe, disk I/O, foreground. ASan and valgrind are clean.
- Not done / stubs: the daemon only watches. Changing priorities is Phase 4; threads and IPC are Phase 5.
- Acceptance: with 8 `stressgen` workers and `latprobe`, all 9 got the right class 0.2 s after the daemon
  had started, and none changed in 60 s. In a real `make -j8` all 69 compiler processes (`cc1`) were BATCH
  from their first class on.
- Problems and fixes:
  1. A process that is a few ms old has used so little CPU time that its share of a CPU is mostly rounding
     (the kernel counts start times in steps of 10 ms). So a newborn process gets no class while it is
     still in its first CPU burst and that has lasted less than the BATCH threshold of 8 ms.
  2. `gcc` only waits for the compiler that it has started, so it looks interactive. At normal priority it
     would pass that on to the next compiler (`fork()`, Ch3). Now everything that a spawner has started
     belongs to its job.
  3. SPEC F3 boosted the children of the foreground app. With a terminal in the foreground, that would have
     boosted a compile as well. Now only helpers that were not started through a shell are boosted.
  4. One sample says nothing about behaviour, so `--dump` takes two, one period apart.
- Next step: Phase 4 (policy engine).

### 2026-12-16: Phase 4, policy engine
- Done:
  - `schedctl.c`: the only file with setter system calls (`setpriority`, `sched_setattr`,
    `sched_setaffinity`). `change.c`: the own settings of every thread of a changed process, how to
    change them and how to take that back. `cgroup.c`: the group for batch jobs. `statefile.c`: the
    records on disk and the lock. `policy.c`: who gets what, in which order.
  - `headroomd` without an option now really works on the system. `--dry-run` only reports, `--restore`
    cleans up after a `kill -9`, `--no-cgroup` and `--reserve-core` are there for the ablations.
  - Tests: `test_policy` works on real child processes and asks the kernel after every step (190 checks
    as a user, 199 as root), `test_statefile`, and pytest tests for signals and for a log that nobody
    reads. ASan, UBSan and valgrind are clean, also for a real run as root.
  - `bench/run_bench.py` knows the mode `optimized` and the ablations.
- Acceptance: `scripts/verify_restore.sh` passes. After 20 s of work all 435 threads on the machine have
  the nice value, policy, real-time priority, allowed CPUs and cgroup from before, both after SIGTERM and
  after SIGKILL with `--restore`.
- Changes to the first design, and why:
  1. **One cgroup, for batch jobs only**, instead of one group for each class. Tried in `loaded` with 5
     alternating rounds of 20 s (medians; one-off, no CSV, and the Mac was not quiet, so not for the
     report):

     | Setup | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 |
     |---|---|---|---|---|---|
     | default | 4.0 ms | 26.3 ms | 72.3 ms | 7.43 ms | 12.54 ms |
     | nice +10 and SCHED_BATCH, no groups | 3.0 ms | 9.8 ms | 17.2 ms | 0.27 ms | 6.97 ms |
     | the same, batch jobs in a group with weight 10 | 3.1 ms | 11.3 ms | 29.7 ms | 0.26 ms | 3.87 ms |
     | the same, and the probe in a group with weight 1000 | 3.0 ms | 11.1 ms | 25.2 ms | 0.26 ms | 4.55 ms |
     | floor (real-time probe, no daemon) | 2.9 ms | 9.5 ms | 15.2 ms | 0.03 ms | 0.17 ms |

     Groups for the other classes brought nothing, and they could do harm: systemd ends a login
     session when its group gets empty. The group for batch jobs stays, because `nice` alone has no
     effect between two login sessions (finding 1 of Phase 0).
  2. INTERACTIVE and IO_BOUND processes keep their own settings. Demoting the few batch jobs has the
     same effect as boosting all the others, and there is much less to undo.
  3. Changes are relative: +10 on top of the value that the thread has itself. So `nice -n 5` keeps its
     meaning, and so do the priorities that a program gives to its own threads.
  4. Only values that are still what the daemon has set are taken back. If the user has used `renice`
     in the meantime, that stays.
  5. A thread that is created later is not changed later, as planned, because it does not have to be:
     the engine repeats its pass over the threads until nothing changes, and from then on every new
     thread inherits the settings (Ch4).
- Problems and fixes:
  1. **Feedback loop.** A demoted CPU hog got only 4% of a CPU. Its bursts per sample looked short, it was
     classified INTERACTIVE, got its priority back, and hogged the CPU again. Now a burst goes on until
     the process gives up the CPU by itself, over several samples if needed. That is also the textbook
     definition (Ch5).
  2. A spawner with few but long jobs lost its status after 5 s, while the jobs were still running. Now
     it stays one as long as one of its jobs runs.
  3. A child can be forked while its parent is being changed. Two rules keep it recognisable: into the
     cgroup last and out of it first, and every child of a changed process gets a record of its own.
  4. The safety audit (`/check-safety`) found four ways in which changes could have stayed behind, all
     fixed and tested now:
     - The daemon died from SIGPIPE when nobody read its log any more (`headroomd --verbose | head`), and
       from SIGQUIT (Ctrl+\).
     - A program that ends only its main thread looks like a zombie, while its other threads go on. It was
       skipped.
     - If the sampler missed a process once, its record was thrown away.
     - Children that had inherited a change were not in the state file until the next change.
- Limits that stay:
  - A system service keeps its cgroup. There its nice value only ranks it among its own processes.
  - An app whose cgroup systemd has removed in the meantime comes back to the root cgroup (logged).
  - With `--no-cgroup`, a child that was forked less than one period before a `kill -9` stays changed.
  - User mode can only lower priorities and not raise them again.
- Not done / stubs: **the effect on latency has not been measured properly yet.** The first try was spoiled
  by a browser on the Mac: even the probe at real-time priority was 2 s late. Threads, IPC and the JSON
  stream are Phase 5.
- Next step: Phase 5 (threads, ring buffer, IPC, overhead).

### 2026-12-16: Phase 5, threads and IPC
- Done:
  - `ringbuf.c`: the bounded buffer between the sampler and the policy thread (Ch6: a mutex and two
    condition variables). If it is full, the oldest snapshot is dropped and counted.
  - `engine.c`: four threads. The main thread waits for signals, the sampler produces snapshots, the policy
    thread consumes them, and with `--json` a fourth one reads commands from stdin.
  - `ipc.c`: one JSON line per sample on stdout, and the commands `enable`, `disable`, `dryrun`, `fg`,
    `period` and `quit` on stdin. Each line also says what the daemon itself costs (`getrusage`).
  - `make tsan` builds with the ThreadSanitizer. `tests/test_daemon.py` talks to the daemon as the GUI will.
- Acceptance, all measured in the VM, whose host holds the CPU at 41% of its speed:

  | Check | Result |
  |---|---|
  | 10 minutes as root with 12 workers, an endless `make -j4` and random commands | 3397 lines, none broken, 0 snapshots dropped, 681 changes, 2.6 to 2.8 MB of memory, all 345 threads unchanged afterwards |
  | `valgrind --leak-check=full`, 142 s, 153 changes | 0 errors, no leaks |
  | ThreadSanitizer: buffer test, daemon tests, daemon as root | no reports; a race built in on purpose gave 2 |
  | 8 bugs built in on purpose | all found by the tests |
  | `scripts/verify_restore.sh 20` | passed, 434 threads |
  | Overhead in `loaded`, 6 runs of 10 s each | median 0.56% of one CPU, with `--json` 0.65% |

- Decisions:
  1. No socket. The GUI starts the daemon itself and has its pipes. A socket would need its own access
     rules, because whoever can write to it changes priorities as root.
  2. Threads that wait are ended with `pthread_cancel`, which is allowed only around the three calls that
     can block (the sleep, the `read` and the `write`). So no thread can end while it holds the mutex or
     has only done half of a change.
  3. Only one line per second lists all processes. The ones in between list those that have run or have got
     a new class.
- Problems and fixes:
  1. With `--json` the daemon needed 1.18% of a CPU. Now processes that have slept for 10 samples are asked
     only at every second one, the lines in between are short, and the ordinary letters of a name no
     longer go through `snprintf`.
  2. The ThreadSanitizer adds a thread of its own to every process, so tests that count threads fail under
     it. `make tsan` runs the buffer test; the daemon is tested with `HR_BUILD=build-tsan` (see Makefile).
  3. A test run with the ThreadSanitizer hung, because its `stressgen` ignored SIGTERM, and left 8 workers
     behind. `run_bench.py` noticed: it refuses to measure next to a foreign load. The tests now always
     use the normal `stressgen`.
  4. The first valgrind run proved nothing: random commands had switched the dry run on, so nothing was
     ever changed. Repeated without them.
- Limits: while something compiles, with many new processes every second, the daemon needs about 1.1% of
  a CPU on this slowed-down machine (one-off measurement).
- Next step: Phase 6 (benchmark).

### 2026-12-18: Phase 6, A/B benchmark
- Done:
  - `bench/run_bench.py`: plans `final` and `quick` (`bench/scenarios.yaml`), the modes `floor` (probe at
    SCHED_FIFO, daemon off), `switching` (optimizer off, on, off, on in one run) and the ablations,
    `--reaction N`, and `--resume`, which goes on after the last complete round of an interrupted run
    and checks that the machine is still the same.
  - `bench/plot.py`: `percentiles.png`, `cdf.png`, `parts.png`, `scenarios.png`, `timeline.png` and
    `tables.md`, all from the raw frames.
  - `scripts/host_log.py`: logs what the Mac does besides the VM, every 30 s.
  - The official run: 15 runs of 20 s per mode and scenario, 285 runs.
- Numbers (`bench/results/final/`, medians of 15 runs):

  | `loaded` | default | Headroom | floor |
  |---|---|---|---|
  | p99 lateness | 28.7 ms | 18.1 ms (-37%) | 16.1 ms |
  | p99 run-queue wait | 12.11 ms | 4.86 ms (-60%) | 0.17 ms |
  | throughput | 3381 units/s | 3343 units/s (-1.1%) | |
  | daemon | | 0.57% of one CPU | |

  Other scenarios, p99 lateness: `loaded-spare` 15.1 to 8.6 ms (floor 8.7), `compile` 21.4 to 17.1 ms
  (floor 17.5), `mixed` 32.5 to 18.8 ms (floor 18.2), `idle` 3.0 to 3.0 ms. Reaction time: median 0.16 s,
  at most 0.41 s.
- Targets of SPEC section 2:
  - **p99 at least 50% lower: missed** (-37%). Even the probe at real-time priority has 16.1 ms, which
    comes from the host and not from Linux; a scheduler could at best reach -44% here. Headroom removes
    85% of what a scheduler can remove, and reaches the floor when the host keeps a CPU for itself
    (`loaded-spare`).
  - Throughput at most 10% lower: met (-1.1%).
  - Overhead under 1%: met in `loaded` (0.57%), `idle`, `loaded-spare` and `mixed` (0.91%); not while
    compiling (1.20%), where hundreds of new processes per second have to be read and classified.
  - Reaction under 2 s: met.
- No tuning was needed: the thresholds of Phase 3 were kept, and all scenarios ran with them.
- Problems and fixes:
  1. The first quick runs were useless for lateness: even `floor` had a p99 of 90 to 119 ms. The Mac's
     screen was on; drawing other windows on the host delays the VM. New method (docs/BENCHMARKING.md):
     screen off, nobody uses the Mac, `host.log` records what else ran, and only that log decides whether
     a round is measured again, never the results.
  2. 5 runs of 60 s became 15 runs of 20 s: a pause of the host spoils one short run, and the median of
     15 leaves it out.
  3. The first official run stopped after 5 rounds: the Mac was put to sleep. `--resume` went on with
     rounds 6 to 15 after a restart of the VM (same C code; env.json lists both parts). Nobody used the
     Mac during the counted rounds; round 3 contains a macOS maintenance job (coreduetd, triald), which
     the method keeps.
  4. The timeline figure was dominated by single runs with host pauses. Now it shows the median and the
     middle half of the runs, and also the run-queue wait.
- Next step: Phase 7 (GUI).

### 2026-12-18: Phase 7, GUI
- Done:
  - `gui/headroom_gui/`: the process table (sortable by numbers, class colours, filter, idle processes
    hidden, right-click to mark the foreground app), two live graphs (p99 wait for a CPU and p99
    lateness over the last 2 s, optimizer periods shaded), the system panel (CPU load, CPU pressure,
    mode, overhead, number of changes), the Benchmark tab (shows the figures of `bench/plot.py`, runs it
    in the background if they are missing), the ON/OFF switch, dry run, period slider, and the live demo
    (3 s warm-up, 20 s off, 20 s on; writes `bench/results/live-<date>-<time>/` in the format of
    `run_bench.py`).
  - `headroomd --disabled`: starts switched off, so the user first sees the system as it is.
  - `latprobe --live`: writes its frames to stdout while it runs, for the graphs.
  - `tests/test_gui.py`: 11 tests with Qt's offscreen platform and the real daemon in user mode.
- Tests: `make test` 12 programs pass; `HR_ROOT_TESTS=1 pytest tests`: 55 passed; every commit built and
  tested on its own.
- Problems and fixes:
  1. The GUI took most of a CPU (one-off profiles with cProfile and perf, no CSV): pyqtgraph redrew the
     axes with their grid at every update, and the table was updated 2.5 times a second. Now the axes
     change only in steps, the grid lines are plain items, the graphs get a new point at most every
     0.35 s, and the table and the CPU bars change once a second (only the lines with all processes).
  2. The GUI sent `disable` right after starting the daemon, but that raced with the first sample.
     A test caught it; `--disabled` makes it certain.
  3. A demo stopped during its warm-up never reported its end, so the settings from before the demo were
     not restored. Now every way to end (time over, button, the load, the probe or the daemon ending)
     goes through one `stop()`.
  4. Starting the probe by hand before any demo raised an exception. Fixed, with a test.
  5. In the Benchmark tab, choosing a folder while `plot.py` was still drawing another one showed
     "plot.py has failed". It now remembers which folder is being drawn.
  6. Two daemon tests failed when the host paused the VM: they demanded more even timing than the
     daemon promises. They now check what is promised (absolute deadlines; no snapshots dropped because
     of a hanging reader).
- Live demo in the picture `docs/img/gui.png` (`bench/results/live-20261218-152348/`, Mac in use):
  p99 wait for a CPU 22.8 to 6.0 ms, p99 lateness 276.6 to 115.0 ms.
- Next step: Phase 8.

### 2026-12-18: Phase 8, deliverables
- Done: `README.md` with the official numbers and figures, `docs/REPORT_DATA.md` (every number and
  figure for the report, with its source), `docs/OS_CONCEPTS.md` (concepts and system calls, checked
  with `strace -f -c`), `docs/DEMO_SCRIPT.md`, `docs/img/gui.png`.
- Clean-clone test (acceptance), in the VM from a git bundle of the final commits, following only
  README.md: `check_env.sh` 1 s, `install_deps.sh` 225 s, `make` and `make test` 13 s, the quick
  benchmark and its figure 414 s: about 11 minutes from the clone to the main figure.
- Problem and fix: in the first attempt `make test` failed once. `test_sampler` compares the sum of the
  CPU time of a process's threads with the process's own clock (10% tolerance), and the host had stopped
  the VM between the reads. The check now gets up to three tries; leaving out one thread on purpose
  still makes it fail every time.
- Final state: `make test` 12 programs pass; `HR_ROOT_TESTS=1 pytest tests`: 55 passed.
- Not done: Phase 9 (sched_ext) is skipped because of the deadline. The names of the authors in README.md,
  the report and the demo video are for the team.

### 2026-12-19: Phase 10, web page (added at the team's request)
- Why: the team wants a web page for the presentation, designed on claude.ai. A page there cannot talk
  to the daemon's pipes, so the project now has a small web bridge that runs next to the daemon.
- Done:
  - `gui/headroom_web/`: the bridge. A Qt program without a window that reuses the GUI's daemon client,
    foreground detection, load, probe and demo, so the page behaves like the window. On 127.0.0.1 only,
    it serves the page, `GET /api/state`, Server-Sent Events (`/api/events`), `POST /api/<request>` and
    the benchmark results. It checks Host and Origin, takes only JSON of at most 1 KiB, and serves result
    files from a fixed list.
  - Ch6 once more: the hub keeps the newest state and gives every page a bounded queue (producer and
    consumers, one mutex). A page that does not keep up is dropped, so the Qt thread never waits for a
    browser. Requests reach the Qt thread through a queued signal and come back through a future.
  - `gui/web/basic.html`: a plain page that uses the whole interface; `docs/WEB_API.md`: the interface;
    `scripts/web_gui.sh`: the page in the Mac's browser, through an SSH tunnel to the bridge in the VM.
  - `scripts/record_web_session.py` and `scripts/make_web_preview.py`: a real recording made through the
    bridge (`bench/results/web-session-20261219-013934/`, with the demo's frames) and the preview data
    made from it, so the page can be designed without the VM.
  - `Foreground` moved to `gui/headroom_gui/foreground.py` (it needs no widgets). The demo reports its
    phases and its numbers (`live.numbers`), which the window and the bridge share.
  - In the VM: a menu entry and a desktop icon start the window.
- Problems and fixes:
  1. Killing the bridge with SIGKILL left `stressgen` running: its workers ended with their parent, but
     its own main process did not. The same gap existed when the window was killed. `stressgen` now asks
     for SIGTERM when its parent dies (`prctl(PR_SET_PDEATHSIG)`) and checks that the parent did not die
     just before. Test: `test_stressgen_never_outlives_its_own_parent`.
  2. Full test runs while the Mac was overloaded (load average 23 to 33) failed one or two timing tests,
     a different one each time (classes under load, the probe's live frames, the warm-up time). The
     three tests, run in turn on the last commit and on the new code (3 rounds), passed on both: it was
     the host, not the change.
  3. The first recording held only the requests: the script did not keep the HTTP response, and when
     Python collected it, it closed the event stream. Fixed, and the recording made again.
  4. The preview could leave out the foreground app when ten processes were busier. Fixed, with a test.
  5. Headless Chrome never finished a screenshot of the page with `--virtual-time-budget`: the event
     stream keeps the network busy. A wrapper page that loads a slow image gives the page time instead.
  6. A race in `stressgen`: a SIGTERM that arrived between `fork()` and `execve()` ran the parent's
     handler in the child, `execve()` forgot it, and that worker never stopped. Now SIGINT and SIGTERM
     stay blocked from the first `fork()` until the new program has its handler, and the parent waits
     for them without missing one. Test: `test_stressgen_stops_also_while_it_starts_its_workers`.
  7. One GUI test crashed twice in about 17 runs on 19 Dec, inside pyqtgraph while the window built its
     graphs (Qt's offscreen platform). Not seen in the runs of 20 Dec; not fixed.

### 2026-12-20: Phase 10 complete, the designed page checked against the real bridge
- Done:
  - `gui/web/index.html`: the page designed on claude.ai. Its recording for the preview is the one that
    `make_web_preview.py` makes from `bench/results/web-session-20261219-013934` (claude.ai's copy was
    identical). Checked by hand: no outside addresses, no `Math.random`, and only the requests of
    `docs/WEB_API.md`.
  - Checked against the real bridge in the VM (full mode), with a copy of the page that clicks
    "Run live demo" itself: the three phases, the live graphs with the shaded Headroom period, the
    result panel and its CSV (`bench/results/live-20261220-115639/`; the Mac was overloaded, load
    average 10 to 24, so the lateness was very high), the Results view with the official numbers, the
    process table and the System panel. When the bridge ended, nothing kept running and no state file
    was left.
- Tests (VM, 20 Dec): `make test` 12 programs pass; `HR_ROOT_TESTS=1 pytest tests`: 66 passed, 1 failed
  (`test_load_is_batch_and_probe_is_interactive`; the Mac's load average was 38, its swap 7 GB full).
  Its file, run 3 times in turn on the last commit and on the new code: the last commit failed once,
  the new code never. The same host problem as point 2 above.
- Problem and fix: a probe that falls behind (the host stops the VM) computes its missed frames without
  a pause and looks like a batch job for a moment. The test expects one label within 2 s, so it fails
  when the host is overloaded. Not changed: the benchmark runs with a quiet host.

### 2026-12-20: The video, the report and the README
- Done:
  - The demo video (4:57, my voice): `docs/video/headroom-demo.mp4`, also shown at the top of the
    README. Its live demo is `bench/results/live-20261220-191124/` (p99 wait for a CPU 50.5 → 6.1 ms;
    the Mac was recording its screen, so the lateness was high: p99 2276.7 → 483.5 ms).
  - The technical report (a claude.ai doc, exported to PDF): every result with its explanation, the
    five figures of `bench/plot.py`, the numbers of every scenario, the six challenges in STAR form and
    a table of the other problems from this log, and four screenshots of the desktop app in the VM.
  - README: what makes Headroom stand out, with the proof of each point; the author; the screenshots
    (`docs/img/gui-*.png`). Their demo run is `bench/results/live-20261220-204857/` (p99 wait
    16.6 → 3.5 ms; the screen was on and the Mac in use).
- Tests: no code changed today; the last run (VM, 20 Dec) is in the entry above.
- Problem found, not fixed: in the screenshots the app shows the daemon using 1.5 to 3.3% of one CPU,
  above the 1% target. In the app the daemon also sends every process to the GUI as JSON five times
  a second (`--json`); the benchmark runs do not, and measured 0.42 to 1.20%. The cost of `--json` was
  not measured on its own. A fix would be to send only the rows that changed since the last sample.
