# SchedPilot: Phased Plan

Work **one phase per Claude Code session** (or more if needed). Each phase ends with:
`make && make test` green, acceptance criteria ticked here, an entry in `docs/PROGRESS.md`, a commit.
Do not start a phase until the previous one's criteria are ticked.

Rough effort for a student team: phases 0 to 8 take about 3 to 4 weeks part time.
Get the "before" numbers (phase 2) early: the whole project is judged on the before/after gap.

---
## Phase 0: Environment and skeleton
- [ ] `scripts/check_env.sh`: prints kernel version, architecture (`uname -m`, must work on aarch64
      and x86_64), virtualization (`systemd-detect-virt`), CPU count, cgroup v2 mounted
      (`/sys/fs/cgroup/cgroup.controllers` contains `cpu`), schedstats available
      (`/proc/self/schedstat` exists), PSI available, X11 or Wayland session, sched_ext available
      (`/sys/kernel/sched_ext`). Exits non-zero on a missing must-have.
- [ ] `scripts/install_deps.sh`: apt packages (build-essential, python3-venv, python3-pyqt6,
      libx11-dev, x11-utils) and `pip install -r requirements.txt` in a venv.
- [ ] Repo layout from ARCHITECTURE.md with empty modules that compile; Makefile with `all`, `test`,
      `clean`, `format` (clang-format), strict warnings.
- [ ] `docs/PROGRESS.md` created; `.gitignore`; MIT LICENSE.
**Accept:** fresh clone -> `scripts/check_env.sh && make && make test` passes.

## Phase 1: procfs sampler
- [ ] `procparse.c`: parse `/proc/[pid]/stat` correctly even when `comm` contains spaces or `)`
      (find the **last** `)`), plus `schedstat` and `status` ctxt switch lines.
- [ ] `sampler.c`: walk `/proc` with `opendir/readdir`, read each file with `open/read/close`,
      tolerate PIDs vanishing mid-read (ENOENT/ESRCH -> skip).
- [ ] Read `/proc/stat` (per-CPU) and `/proc/pressure/cpu`.
- [ ] `schedpilotd --dump [--json]` prints one table/snapshot and exits (no root needed).
- [ ] Tests with fixture files, including a tricky comm like `(my) proc`.
**Accept:** `--dump` matches `ps -eo pid,comm,ni,cls,psr` for nice/policy/CPU on 10 random PIDs;
one full sample of ~300 PIDs takes < 15 ms (measure and log).

## Phase 2: Measurement tools and baseline
- [ ] `tools/latprobe.c` per SPEC F7: options `--period-us 5000 --work-us 500 --duration 60
      --out file.csv`; prints p50/p95/p99/max lateness on exit; uses `mlockall` optional flag off by default.
- [ ] `tools/stressgen.c`: `--workers N --duration S --kind cpu|mixed --seed K`; `fork`+`execve`
      of itself in worker mode, results back via `pipe`, `waitpid` for all; prints total work units.
- [ ] `bench/run_bench.py` first version: scenario "idle" and "loaded" (workers = 2 x CPUs),
      optimizer not involved yet. Writes CSV + `summary.json`.
- [ ] Record baseline numbers in PROGRESS.md.
**Accept:** loaded p99 latency is clearly worse than idle p99 (this is the problem we solve). If it
is not, increase load or reduce probe period until it is, and document the chosen scenario.

## Phase 3: Classifier and foreground detection
- [ ] `classifier.c`: features, EMA, rules and hysteresis exactly as ARCHITECTURE section 5;
      thresholds from `config/schedpilot.conf`.
- [ ] Unit tests with synthetic sample sequences: a CPU hog becomes BATCH after 3 ticks; a process
      that sleeps 95% stays INTERACTIVE; a flapping process does not change class.
- [ ] `gui/schedpilot_gui/fg_detect.py` (X11) and a tiny CLI `tools/fgwatch.py` that prints the
      active window PID; daemon accepts `fg <pid>` and applies it to the whole thread group.
- [ ] `--dump` and dry-run output show classes.
**Accept:** with `stressgen` + `latprobe` running, `--dry-run --verbose` labels stressgen workers
BATCH and latprobe INTERACTIVE within 2 s, and labels stay stable for 60 s.

## Phase 4: Policy engine (syscalls)
- [ ] `sp_sched_attr.h` wrappers for `sched_setattr`/`sched_getattr` via `syscall()`.
- [ ] `policy.c`: save originals, apply per-class row (nice, policy, affinity), diff-based, restore
      single PID and restore all.
- [ ] `cgroup.c`: create `schedpilot.slice` + subgroups, enable `cpu` controller in
      `cgroup.subtree_control`, set `cpu.weight`, move PIDs, teardown. Graceful fallback.
- [ ] Deny list, kthread/PID 1/self filtering, no RT policies (assert).
- [ ] `sigaction` for SIGINT/SIGTERM/SIGHUP -> clean restore. Test: kill daemon mid-run and check
      with `ps -o ni,cls,psr` that every touched process is back to its original values.
**Accept:** `scripts/verify_restore.sh` passes (start load, run daemon 20 s, SIGTERM, compare
before/after `ps` snapshots: identical for surviving processes).

## Phase 5: Multithreaded daemon and IPC
- [ ] `ringbuf.c` bounded buffer with mutex + condvars, drop-oldest policy, unit test with 2 threads
      and 100k items (no loss when consumer keeps up, counted drops when it does not).
- [ ] Sampler/policy/ipc threads as ARCHITECTURE section 4.
- [ ] JSON line output and stdin commands; `/run/schedpilot.sock` optional.
- [ ] Overhead self-measurement with `getrusage(RUSAGE_SELF)` reported in each JSON line.
**Accept:** runs 10 minutes under load with no crash, no leak (`valgrind --leak-check=full` on a
2-minute run clean), overhead < 1% at 200 ms period; ThreadSanitizer build (`make tsan`) clean.

## Phase 6: A/B benchmark and tuning
- [ ] `run_bench.py` modes: `default`, `optimized` (and later `scx`). Each run: start load, start
      latprobe, (start daemon), wait warm-up 5 s, measure N s, stop all, cool-down 5 s.
- [ ] Alternate modes run by run (A B A B ...) to cancel drift; 5 runs each minimum.
- [ ] `plot.py`: latency CDF (both modes), p50/p95/p99 bar chart with error bars, throughput bar,
      timeline of latency with daemon ON/OFF shading.
- [ ] Ablation: nice only / + SCHED_BATCH / + affinity / + cgroup weight, to show which part helps.
- [ ] Tune thresholds only on scenario "loaded"; then validate on a second scenario
      ("compile": building a real project with `make -j$(nproc)`) without retuning.
**Accept:** `bench/results/final/` has summary + figures; targets from SPEC section 2 met or the
gap explained in PROGRESS.md.

## Phase 7: GUI
- [ ] `daemon_client.py`: spawn daemon with `pkexec`/`sudo -n` via `QProcess`, parse JSON lines,
      send commands; reconnect handling; attach to socket mode.
- [ ] Views from SPEC F9: process table (sortable, class colours, filter), live latency graph
      (rolling p99 of a latprobe the GUI can start), system panel, benchmark tab (loads a results dir).
- [ ] Big ON/OFF switch and a "Run live demo" button: starts stressgen + latprobe, runs 20 s OFF then
      20 s ON, so the graph visibly drops. This is the demo money shot.
- [ ] GUI stays smooth (update at most 5 Hz, model/view, no blocking calls on the UI thread).
**Accept:** live demo button shows the drop clearly on the test machine; screenshots saved to
`docs/img/`.

## Phase 8: Polish and deliverables
- [ ] README.md from `README_TEMPLATE.md` with real numbers and figures.
- [ ] `docs/REPORT_DATA.md`: every number and figure the report needs, with its source CSV.
- [ ] Code comments map to chapters; `docs/OS_CONCEPTS.md` table: concept -> file:function.
- [ ] Final full clean-clone test on a fresh VM following README only.
**Accept:** someone else can clone, build and reproduce the main figure in under 15 minutes.

## Phase 9 (stretch): sched_ext scheduler
- [ ] Check kernel >= 6.12 with `CONFIG_SCHED_CLASS_EXT=y`; install clang, libbpf-dev, bpftool.
      Ubuntu 24.04's kernel is too old: on a Mac, use a second VM with Ubuntu 25.04+ (arm64 on
      Apple Silicon; BPF and sched_ext work on arm64).
- [ ] `scx/scx_pilot.bpf.c` + loader: two dispatch queues (fast for FG/INTERACTIVE, normal for rest),
      BPF hash map pid -> class updated by schedpilotd through the `bpf()` syscall (libbpf).
      Built on the documented sched_ext API; cite the kernel docs and scx examples used as reference.
- [ ] Watchdog awareness: if the BPF scheduler misbehaves, the kernel falls back to the default
      scheduler; document this safety property.
- [ ] Third benchmark mode `scx`; add to plots and README.
**Accept:** loads, survives 10 minutes of load, benchmarked against both other modes.
