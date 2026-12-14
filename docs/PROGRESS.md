# SchedPilot: Progress Log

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
     processes ("no internal processes"). Fix: `/sys/fs/cgroup/schedpilot`, restore falls back to
     the root cgroup with a log line, tested in `verify_restore.sh`.
  6. Short jobs (`cc1` in `make -j`) finished before they could be classified. Fix: the first
     label is given at once (newborns are judged on their counters since `fork()`), and
     "spawner" parents get the BATCH row so their children inherit it through `fork()`.
  7. The overhead target (< 1% = 2 ms per 200 ms tick) contradicted Phase 1's 15 ms per sample.
     Fix: incremental reads (`status` only for processes that ran), 2 ms steady-state target.
  8. glibc >= 2.41 defines `struct sched_attr` (clash) -> `struct sp_sched_attr`; `--fg PID` in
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
