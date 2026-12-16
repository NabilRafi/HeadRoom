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
