# Headroom: Phased Plan

Work **one phase per Claude Code session** (or more if needed). Each phase ends with:
`make && make test` green, acceptance criteria ticked here, an entry in `docs/PROGRESS.md`, a commit.
Do not start a phase until the previous one's criteria are ticked.

Rough effort for a student team: phases 0 to 8 take about 3 to 4 weeks part time.
Get the "before" numbers (phase 2) early: the whole project is judged on the before/after gap.

---
## Phase 0: Environment and skeleton
- [x] `scripts/check_env.sh`: prints kernel version, architecture (`uname -m`, must work on aarch64
      and x86_64), virtualization (`systemd-detect-virt`), CPU count, cgroup v2 mounted
      (`/sys/fs/cgroup/cgroup.controllers` contains `cpu`), schedstats available
      (`/proc/self/schedstat` exists and counts), PSI available, X11 or Wayland session, sched_ext
      available (`/sys/kernel/sched_ext`). Exits non-zero on a missing must-have: Linux, cgroup v2
      with `cpu`, working schedstat, at least 2 CPUs, gcc and make. Missing PSI, X11, a 4th CPU,
      sched_ext or a CPU governor only warn.
- [x] `scripts/install_deps.sh`: apt packages (build-essential, python3-venv, python3-pyqt6,
      pyqt6-dev-tools, libx11-dev, x11-utils, clang-format, valgrind) and
      `pip install -r requirements.txt` in a venv made with `--system-site-packages` (Ubuntu 24.04
      blocks system-wide pip, and apt's PyQt6 must stay visible inside the venv).
- [x] Repo layout from ARCHITECTURE.md with empty modules that compile; Makefile with `all`, `test`,
      `clean`, `format` (clang-format), strict warnings.
- [x] `docs/PROGRESS.md` created; `.gitignore`; MIT LICENSE.
**Accept:** fresh clone -> `scripts/check_env.sh && make && make test` passes.
*Passed 2026-12-16 in the VM.*

## Phase 1: procfs sampler
- [x] `procparse.c`: parse `/proc/[pid]/stat` correctly even when `comm` contains spaces or `)`
      (find the **last** `)`; kernel thread names can exceed 15 characters, so copy with a limit),
      including `num_threads` and `starttime`, plus `schedstat` and `status` ctxt switch lines.
- [x] `sampler.c`, `procread.c`: read `/proc` with plain system calls, tolerate PIDs vanishing
      mid-read (ENOENT/ESRCH -> skip). Incremental reads as in ARCHITECTURE section 5: the CPU-time
      clock of every process, and `stat`/`schedstat`/`status` only for new PIDs and PIDs that ran;
      new PIDs found through `/proc/loadavg`; kernel threads recognised once.
- [x] Thread aggregation: for a process with several threads that ran, sum `task/[tid]/schedstat`
      over all threads (and `status` over the threads that ran).
- [x] Read `/proc/stat` (per-CPU) and `/proc/pressure/cpu`.
- [x] `headroomd --dump [--json]` prints one table/snapshot and exits (no root needed).
- [x] Tests with fixture files, including a tricky comm like `(my) proc` and a long kernel thread name.
**Accept:** `--dump` matches `ps -eo pid,comm,ni,cls,psr` for nice/policy/CPU on 10 random PIDs;
a process whose main thread sleeps while 4 other threads spin shows run time summed over all its
threads, not the main thread's ~0; a cold full sample of ~300 PIDs takes < 15 ms and a
steady-state tick averages < 2 ms over 60 s (measure and log).
*2026-12-16: passed, except for the cold sample: 32 ms (median) instead of 15 ms. It happens once, when
the daemon starts; the test machine's CPU was capped at 41% of its speed. Steady state with 300 PIDs:
1.3 ms (0.66% of one CPU). Details in PROGRESS.md.*

## Phase 2: Measurement tools and baseline
- [x] `tools/latprobe.c` per SPEC F7 (single-threaded: the probe runs in the main thread): options
      `--period-us 5000 --work-us 500 --duration 60 --out file.csv`; prints p50/p95/p99/max
      lateness on exit; uses `mlockall` optional flag off by default.
- [x] `tools/stressgen.c`: `--workers N --duration S --kind cpu|mixed --seed K`; `fork`+`execve`
      of itself in worker mode, results back via `pipe`, `waitpid` for all; prints total work units.
- [x] `bench/run_bench.py` first version: scenario "idle" and "loaded" (workers = 2 x CPUs),
      optimizer not involved yet. Writes CSV + `summary.json`.
- [x] Record baseline numbers in PROGRESS.md.
**Accept:** loaded p99 latency is clearly worse than idle p99 (this is the problem we solve). If it
is not, increase load or reduce probe period until it is, and document the chosen scenario.
*Passed 2026-12-16: p99 43.1 ms loaded against 6.0 ms idle (medians of 3 runs).*

## Phase 3: Classifier and foreground detection
- [x] `classifier.c`: features, EMA, rules, first label and hysteresis exactly as ARCHITECTURE
      section 5; spawner credits; thresholds, deny list and `spawner_never` from
      `config/headroom.conf`.
- [x] Unit tests with synthetic sample sequences: a CPU hog that shares its CPU with another hog
      (~50% CPU, preempted every ~3 ms, almost no voluntary switches) becomes BATCH; a process born
      within the last period is labelled on its first sample; a process that sleeps 95% stays
      INTERACTIVE; a flapping process does not change class; a parent credited by 3 short BATCH
      children within 5 s becomes a spawner, while a shell in `spawner_never` does not.
- [x] `gui/headroom_gui/fg_detect.py` (X11) and a tiny CLI `tools/fgwatch.py` that prints the
      active window PID; daemon accepts `--fg PID` and applies it to the whole thread group (the
      stdin `fg <pid>` command arrives with the IPC thread in Phase 5).
- [x] `--dump` and dry-run output show classes.
**Accept:** with `stressgen` + `latprobe` running, `--dry-run --verbose` labels stressgen workers
BATCH and latprobe INTERACTIVE within 2 s, and labels stay stable for 60 s.
*Passed 2026-12-16: all labels 0.2 s after the start, none changed in 60 s.*

## Phase 4: Policy engine (syscalls)
- [x] `hr_sched_attr.h`: wrappers `hr_sched_setattr`/`hr_sched_getattr` via `syscall()` around
      `struct hr_sched_attr` (prefixed so they never clash with glibc >= 2.41's `sched_setattr`).
- [x] `policy.c`, `change.c`, `schedctl.c`: save originals per thread, apply the row of SPEC F4 (nice,
      policy, affinity) to every thread, diff-based, restore single PID and restore all; children of
      changed processes take their parent's originals; spawners.
- [x] `cgroup.c`: create `/sys/fs/cgroup/headroom` for the batch jobs, enable the `cpu` controller in
      `cgroup.subtree_control`, set `cpu.weight`, move PIDs, teardown. Restore falls back to the root
      cgroup (logged) when the original cgroup is gone or refuses the PID. Graceful fallback when
      cgroups are unavailable.
- [x] Deny list with defaults, kthread/PID 1/self/ancestor filtering, never touch threads on
      SCHED_FIFO/RR/DEADLINE/IDLE, no RT policies (refused by `schedctl_set`). IDLE is a label only.
- [x] State file, `--restore` and single-instance lock (`flock`), as SPEC F5.
- [x] `sigaction` for SIGINT/SIGTERM/SIGHUP/SIGQUIT -> clean restore. Test: kill daemon mid-run and
      check that every touched process is back to its original values.
**Accept:** `scripts/verify_restore.sh` passes: start load, run daemon 20 s, SIGTERM, compare nice
value, policy, real-time priority, allowed CPUs and cgroup of every thread on the machine before and
after: identical for all that still exist. It also covers a multithreaded process, a process whose
original cgroup was removed during the run (it must end in the root cgroup, with a log line), and
`kill -9` of the daemon followed by `headroomd --restore`.
*Passed 2026-12-16 (435 threads compared). Two changes to the plan, reasons in PROGRESS.md: one cgroup
for batch jobs instead of four, and the allowed CPUs are compared instead of `psr`, the CPU that a
thread ran on last, which changes all the time.*

## Phase 5: Multithreaded daemon and IPC
- [x] `ringbuf.c` bounded buffer with mutex + condvars, drop-oldest policy, unit test with 2 threads
      and 100k items (no loss when consumer keeps up, counted drops when it does not).
- [x] Sampler/policy/ipc threads as ARCHITECTURE section 4.
- [x] JSON line output and stdin commands; the optional `/run/headroom.sock` is left out (PROGRESS.md).
- [x] Overhead self-measurement with `getrusage(RUSAGE_SELF)` reported in each JSON line.
**Accept (passed 2026-12-16):** runs 10 minutes under load with no crash, no leak (`valgrind
--leak-check=full` on a 2-minute run clean), overhead < 1% at 200 ms period; ThreadSanitizer build
(`make tsan`) clean.

## Phase 6: A/B benchmark and tuning
- [x] `run_bench.py` modes: `default`, `optimized` (and later `scx`). Each run: start load, start
      latprobe, (start daemon), wait warm-up 5 s, measure N s, stop all, cool-down 5 s.
      (Also `floor`, `switching`, and the ablation modes; cool-down 2 s in the final plan.)
- [x] Alternate modes run by run (A B A B ...) to cancel drift; 5 runs each minimum. (15 in the final plan.)
- [x] `plot.py`: latency CDF (both modes), p50/p95/p99 bar chart with error bars, throughput bar,
      timeline of latency with daemon ON/OFF shading.
- [x] Ablation: nice only / + SCHED_BATCH / + cgroup weight (= default `optimized` mode) /
      + reserved core (`--reserve-core`), to show which part helps and what the reserved core costs
      in throughput.
- [x] Tune thresholds only on scenario "loaded"; then validate on a second scenario
      ("compile": building a real project with `make -j$(nproc)`) without retuning. (No tuning was
      needed; `compile`, `mixed` and `loaded-spare` were measured with the same settings.)
**Accept:** `bench/results/final/` has summary + figures; targets from SPEC section 2 met or the
gap explained in PROGRESS.md. **Done** (p99 target missed, explained in PROGRESS.md, 2026-12-18).

## Phase 7: GUI
- [x] `daemon_client.py`: spawn daemon with `pkexec`/`sudo -n` via `QProcess`, parse JSON lines,
      send commands; reconnect handling; attach to socket mode. (No socket: decided in Phase 5. If the
      daemon ends, the GUI offers to start it again.)
- [x] Views from SPEC F9: process table (sortable, class colours, filter), live latency graph
      (rolling p99 of a latprobe the GUI can start), system panel, benchmark tab (loads a results dir).
- [x] Big ON/OFF switch and a "Run live demo" button: starts stressgen + latprobe, runs 20 s OFF then
      20 s ON, so the graph visibly drops; the run's CSVs go to `bench/results/live-<timestamp>/`.
      This is the demo money shot.
- [x] GUI stays smooth (update at most 5 Hz, model/view, no blocking calls on the UI thread).
**Accept:** live demo button shows the drop clearly on the test machine; screenshots saved to
`docs/img/`. **Done** (2026-12-18).

## Phase 8: Polish and deliverables
- [x] README.md from `README_TEMPLATE.md` with real numbers and figures.
- [x] `docs/REPORT_DATA.md`: every number and figure the report needs, with its source CSV.
- [x] Code comments map to chapters; `docs/OS_CONCEPTS.md` table: concept -> file:function.
- [x] Final full clean-clone test on a fresh VM following README only. (A fresh clone in the same VM,
      with `install_deps.sh` into a new `.venv`; there was no time for a second VM.)
**Accept:** someone else can clone, build and reproduce the main figure in under 15 minutes.
**Done** (about 11 minutes, 2026-12-18).

## Phase 9 (stretch): sched_ext scheduler
- [ ] Check kernel >= 6.12 with `CONFIG_SCHED_CLASS_EXT=y`; install clang, libbpf-dev, bpftool.
      Ubuntu 24.04's HWE kernel has it (7.0 in our VM); its original 6.8 kernel is too old. BPF and
      sched_ext work on arm64 too.
- [ ] `scx/scx_pilot.bpf.c` + loader: two dispatch queues (fast for FG/INTERACTIVE, normal for rest),
      BPF hash map pid -> class updated by headroomd through the `bpf()` syscall (libbpf).
      Built on the documented sched_ext API; cite the kernel docs and scx examples used as reference.
- [ ] Watchdog awareness: if the BPF scheduler misbehaves, the kernel falls back to the default
      scheduler; document this safety property.
- [ ] Third benchmark mode `scx`; add to plots and README.
**Accept:** loads, survives 10 minutes of load, benchmarked against both other modes.

## Phase 10: Web page (added 2026-12-19 at the team's request)
- [x] Web bridge `gui/headroom_web`: the GUI's daemon client, foreground, probe, load and demo without a
      window; page, Server-Sent Events, JSON requests and results over HTTP on 127.0.0.1 only.
- [x] `docs/WEB_API.md`; `gui/web/basic.html`, a plain page that uses every part of it.
- [x] Tests (`tests/test_web.py`): requests, events, the demo, other sites refused, nothing stays when
      the bridge ends (also after SIGKILL: stressgen now ends with its parent).
- [x] `scripts/web_gui.sh`: the page in the Mac's browser, the bridge in the VM over SSH.
- [x] Preview data for designing the page without the VM: a real recording made through the bridge
      (`scripts/record_web_session.py`, `bench/results/web-session-*`), shortened by
      `scripts/make_web_preview.py` without changing a value.
- [x] The presentation page `gui/web/index.html`, designed by the team (claude.ai), checked against the
      real bridge.
**Accept:** every control of the window works from the page; the live demo shows the drop.
