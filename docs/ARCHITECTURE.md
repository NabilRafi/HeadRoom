# Headroom: Architecture

## 1. Big picture
```
 +-------------------- user space ---------------------------------------------+
 |                                                                             |
 |  PyQt6 GUI (gui/)                  bench/run_bench.py                       |
 |   | spawns daemon via pkexec/sudo   | runs scenarios A/B, collects CSVs      |
 |   | stdin: commands                 |                                        |
 |   v stdout: JSON lines (pipe)       v                                        |
 |  +------------------- headroomd (C, pthreads) --------------------------+    |
 |  |  [sampler thread] --snapshots--> [ring buffer] --> [policy thread]   |    |
 |  |   reads /proc every period        mutex + 2 condvars   classify,     |    |
 |  |                                    (producer-consumer) apply,        |    |
 |  |                                                         publish     |    |
 |  |  [ipc thread] reads stdin commands, sets atomic variables            |    |
 |  +----------------------------------------------------------------------+    |
 |        | read                       | setpriority / sched_setattr /          |
 |        v                            v sched_setaffinity / write cgroup files |
 +--------|----------------------------|----------------------------------------+
          | procfs                     | syscalls, cgroupfs
 +--------v----------------------------v---------------- kernel ---------------+
 |  /proc/[pid]/{stat,schedstat,status}   EEVDF scheduler, cgroup v2 cpu ctrl   |
 |  /proc/pressure/cpu                    (stretch: sched_ext BPF scx_pilot)    |
 +-----------------------------------------------------------------------------+
```

## 2. Repository layout
```
headroom/
  CLAUDE.md  README.md  Makefile  LICENSE  .clang-format  requirements.txt
  config/headroom.conf            # thresholds, deny list, spawner_never, weights (key = value)
  include/                        # public headers
    hr_types.h                    # proc_sample_t, proc_state_t, class enum
    hr_sched_attr.h               # struct hr_sched_attr + hr_sched_setattr/getattr wrappers
                                  # (prefixed: glibc >= 2.41 defines its own struct sched_attr)
  daemon/
    main.c                        # args, configuration file, --dump
    engine.c/.h                   # the running daemon: threads, signals, final restore
    sampler.c/.h                  # decides what to read each tick, builds the snapshot
    procread.c/.h                 # reads one process from /proc, with all its threads
    procparse.c/.h                # parse stat/schedstat/status text -> struct (unit tested)
    classifier.c/.h               # EMA, features, hysteresis, spawner credits (pure, unit tested)
    policy.c/.h                   # who gets what; saves, changes and restores in that order
    change.c/.h                   # one changed process: the own settings of its threads, apply, undo
    schedctl.c/.h                 # the setter system calls for one thread, and nothing else has them
    cgroup.c/.h                   # cgroup v2 group setup, move pid, root fallback, teardown
    statefile.c/.h                # saved-originals state file for --restore (unit tested), lock
    ringbuf.c/.h                  # bounded buffer, mutex + condvars
    proctable.c/.h                # hash map (pid, starttime) -> proc_state_t
    ipc.c/.h                      # JSON lines, table for --dump, command reader
    config.c/.h                   # config file parser
    log.c/.h  util.c/.h
  tools/
    latprobe.c                    # interactive latency probe (single-threaded)
    stressgen.c                   # deterministic CPU/IO background load
    fgwatch.py                    # prints the PID of the active X11 window
  scripts/
    check_env.sh  install_deps.sh  verify_restore.sh
    vm.sh                         # dev helper: edit on a host, build and test in a Linux VM over SSH
    web_gui.sh                    # the web page in the host's browser: the bridge in the VM, over SSH
    record_web_session.py         # records what the bridge sends during a real session (in the VM)
    make_web_preview.py           # the web page's preview data, from such a recording
    host_log.py                   # runs on a Mac host: what else does it do during a benchmark?
  tests/
    fixtures/proc/...             # captured /proc files for parser tests
    test.h                        # tiny CHECK() harness (no external framework)
    test_sched_attr.c test_log.c test_procparse.c test_sampler.c test_classifier.c
    test_ringbuf.c test_config.c test_statefile.c test_ipc.c test_util.c test_proctable.c
    test_policy.c                 # real child processes, as a user and as root
    test_dump.py                  # pytest: headroomd --dump against ps
    test_tools.py                 # pytest: latprobe, stressgen, run_bench.py and plot.py
    test_classify.py              # pytest: headroomd --dry-run with real processes
    test_daemon.py                # pytest: headroomd --json as the GUI uses it, and how that can fail
    test_gui.py                   # pytest: the GUI without a screen (Qt offscreen), with the real daemon
    test_web.py                   # pytest: the web bridge with the real daemon, its security, its demo
    perf_sampler.c                # measures the cost of sampling (not part of make test)
  bench/
    run_bench.py  plot.py  scenarios.yaml  nice-only.conf
    results/<run id>/...          # raw CSV, env.json, summary.json, tables.md, figures/
  gui/headroom_gui/
    __main__.py                   # options, starts the window
    app.py                        # main window
    foreground.py                 # Foreground: the active window or a marked app (QtCore only)
    daemon_client.py              # starts headroomd --json --disabled, reads its lines, sends commands
    live.py                       # latprobe --live, stressgen, and the live demo (20 s off, 20 s on)
    models.py                     # the process table as a Qt model, with sorting and filter
    style.py                      # colours (the same as in bench/plot.py) and style sheet
    views/process_table.py  views/latency_plot.py  views/bench_view.py  views/system_panel.py
    fg_detect.py                  # X11 active window -> pid
  gui/headroom_web/               # web bridge: the classes above without a window, over HTTP
    __main__.py                   # options, signals; serves on 127.0.0.1:8323
    controller.py                 # Qt thread: daemon client, probe, load, demo -> events; requests -> commands
    hub.py                        # newest state + one bounded event queue per page (producer-consumer)
    server.py                     # HTTP threads: page, Server-Sent Events, requests, results; Host/Origin checks
  gui/web/
    basic.html                    # plain page that uses the whole API; index.html: the presentation page
  scx/                            # stretch: sched_ext BPF scheduler
  docs/  (SPEC, ARCHITECTURE, PLAN, BENCHMARKING, PROGRESS, REPORT_OUTLINE, REPORT_DATA, OS_CONCEPTS,
         DEMO_SCRIPT, WEB_API, img/)
```

## 3. Core data structures
```c
typedef enum { HR_CLASS_UNKNOWN, HR_CLASS_INTERACTIVE, HR_CLASS_BATCH,
               HR_CLASS_IO_BOUND, HR_CLASS_IDLE } hr_class_t;

typedef struct {               /* one raw reading of one process, like a slice of its PCB */
    pid_t pid, ppid;
    unsigned long long starttime;               /* clock ticks after boot; (pid, starttime) = identity */
    char comm[16];             /* copied with a limit: kernel thread names can be longer */
    char state;                /* R S D Z T ... (main thread) */
    unsigned long flags;       /* PF_KTHREAD = 0x00200000 */
    int num_threads;
    unsigned long long utime, stime;            /* clock ticks, all threads */
    unsigned long long cpu_ns; /* CPU-time clock of the whole process, read every tick */
    unsigned long long run_ns, wait_ns, slices; /* schedstat, summed over threads */
    unsigned long long vol_cs, nonvol_cs;       /* status, summed over threads */
    int nice, policy, processor;                /* main thread */
    double t;                  /* time of the full reading (CLOCK_MONOTONIC, s) */
    bool detailed;             /* read in full this tick; if not, all but cpu_ns is the last reading */
} proc_sample_t;

typedef struct {               /* how the kernel schedules one thread */
    int nice, policy;
    unsigned long long flags;  /* SCHED_FLAG_RESET_ON_FORK: kept as it is */
    unsigned long long slice;  /* a time slice that the program has chosen itself; 0: the default */
    cpu_set_t cpus;            /* affinity */
} sched_settings_t;

typedef struct {               /* what the daemon remembers between samples */
    proc_sample_t last;        /* last full reading (last.t says when it was taken) */
    double tau_burst_ms;       /* Ch5 exponential average of the CPU burst */
    double burst_ms;           /* CPU time since it last gave up the CPU by itself */
    double cpu_share, run_share, vol_ratio, d_state_share;
    unsigned d_hist;           /* last 10 samples, 1 bit each: was it in state D? */
    unsigned idle_ticks;       /* consecutive samples below the IDLE threshold */
    hr_class_t cls, pending_cls; int pending_count;   /* hysteresis (class changes only) */
    hr_class_t prev_cls; bool changed;                /* for the log: class changed in this tick */
    bool young;                /* not labelled yet, and followed since its birth */
    bool ours, denied;         /* the daemon or an ancestor of it; never to be changed */
    bool shell;                /* in spawner_never: what it starts is a job of its own */
    bool is_fg, spawner, of_spawner;                  /* of_spawner: started by a spawner */
    bool fresh, hands_off;     /* new in this tick; the kernel does not let us change it */
    struct change *change;     /* NULL: it has its own settings */
    double credit_t[8]; int n_credits; double job_t;  /* recent spawner credits, last job seen */
} proc_state_t;

typedef struct {               /* what the daemon does to a kind of process (SPEC F4) */
    int nice;                  /* added to the own nice value of every thread */
    bool batch, group;         /* SCHED_BATCH; moves to the cgroup for batch jobs */
    int skip_cpu;              /* the reserved CPU, or -1 */
} treatment_t;

typedef struct change {        /* one changed process (daemon/change.h) */
    pid_t pid; unsigned long long starttime;
    treatment_t now, before;   /* in effect, and until the last change */
    unsigned long since;       /* tick of the last change */
    bool from_file;            /* left behind by a daemon that was killed */
    char *cgroup;              /* its own cgroup; NULL: it is not moved */
    struct { pid_t tid; sched_settings_t s; } *orig;  /* own settings: main thread first, others */
    size_t n_orig, cap_orig;                          /* only if they differ from it */
} change_t;
```
Snapshot (`snapshot_t`) = array of `proc_sample_t` for all user processes + `/proc/stat` totals + PSI +
timestamps + the period, which can change at run time. Kernel threads are only counted: the daemon never touches them, so they stop here.

## 4. Threads and synchronization (Ch4, Ch6)
| Thread | Does | Shares |
|---|---|---|
| main | starts the threads, waits for a signal (`sigsuspend`), stops and joins them, final restore | nothing while the others run |
| `hr-sampler` (producer) | `clock_nanosleep(TIMER_ABSTIME)` loop; builds a snapshot; puts it into the ring buffer | ring buffer; reads the period |
| `hr-policy` (consumer) | takes a snapshot, updates the process table, classifies, applies the differences, writes the JSON line | ring buffer; reads the other controls |
| `hr-ipc` (only with `--json`) | blocking `read` on stdin, carries out commands | writes the controls |

`ps -T -p $(pgrep headroomd)` shows them. The process table, the policy engine and the output belong to
the policy thread alone, so they need no lock.

**Ring buffer** (`ringbuf.c`): 4 snapshots, one `pthread_mutex_t` and the condition variables
`not_full` and `not_empty`. This is the bounded-buffer problem of Ch6 with one difference: the producer
has a schedule. If the buffer is still full when its next sample is due, it drops the oldest snapshot
(counted as `dropped`). Snapshots are exchanged, not copied, so no tick allocates memory.

**Controls** (`controls_t` in `ipc.h`): `enabled`, `dry_run`, `fg_pid` and `period_ms` are C11 atomic
variables. Each makes sense without the others, so they need no lock. A new value counts from the next
sample on.

**Signals** (Ch4): SIGINT, SIGTERM, SIGHUP and SIGQUIT are blocked in every thread before the threads
start. Only main lets them in, and only while it waits in `sigsuspend`. So the handler, which sets a
flag, never interrupts any work, and the clean-up cannot be interrupted by a second Ctrl+C. The
command `quit`, the end of stdin and a broken stdout end the daemon in the same way: the thread that
notices sends SIGTERM to its own process. SIGPIPE is ignored, because the daemon must be able to clean
up after the reader of its output is gone.

**Stopping the threads** (Ch4, deferred cancellation): `ringbuf_close` wakes up whoever waits at the
buffer. A thread that waits for the next sample, for a command or for room in its output is cancelled
with `pthread_cancel`. Threads allow that only around these three calls (`allow_cancel` in `util.c`),
so none can end in the middle of its work, for example between saving the settings of a process
and changing them.

Restore: take every process of the last snapshot back to its own settings, then go on with new
snapshots until three in a row show nothing left to do, because processes fork in the meantime. At
last, give everyone who is still in the `headroom` cgroup the settings of an ancestor, and remove the
group and the state file.

## 5. Per-tick algorithm (policy thread)
1. For each PID in snapshot: find or create its `proc_state_t`, keyed by (pid, starttime). Mark it as
   denied if it must never be changed (PID 1, self, the daemon's ancestors, GUI PID, deny list). It
   still gets a class, which the GUI shows; only step 9 skips it.
2. Compute deltas against `last` over `dt` = time since `last` was read (not the nominal period):
   `d_run`, `d_wait`, `d_vol`, `d_nonvol`. A process born at most two periods ago uses its counters as
   they are: they start at zero at `fork()`. (Two, because it can be found one tick late.)
3. Features: `cpu_share = d_run / dt`; `run_share = (d_run + d_wait) / dt`; burst
   `t = d_run / max(d_vol, 1)` (CPU time per voluntary switch: the Ch5 CPU burst). With `d_vol = 0` the
   burst goes on, and `d_run` is added to it in the next window, up to one period;
   `vol_ratio = d_vol / (d_vol + d_nonvol)` (0 if it ran without any switch); `d_state_share` over
   the last 10 samples.
4. If `d_run > 0`: `tau = a*t + (1-a)*tau` (`tau` starts at the first measured `t`).
5. Candidate class from rules (thresholds from config, defaults):
   - IDLE: cpu_share < 1% for 5 s, and not in state R (ready, but without a CPU);
   - IO_BOUND: d_state_share > 30%;
   - BATCH: run_share > 60% and tau > 8 ms and vol_ratio < 0.5;
   - no class yet: a process without a class that has not paused once and has not run for 8 ms;
   - INTERACTIVE: otherwise if it ran at all (short bursts, mostly voluntary switches).
   FOREGROUND flag overrides to INTERACTIVE and boosts. It is set for the process with the active
   window and for those of its descendants that have no shell (`spawner_never`) in between.
6. Commit: the first class is committed at once; a later change needs 3 equal candidate readings
   (hysteresis).
7. Spawners: if the first class of a newborn process is BATCH, credit its ancestors, stopping
   before the first one that is denied, in `spawner_never` or part of the foreground app. An
   ancestor with 3 credits within 5 s becomes a spawner. It and everything it has started (up to a
   shell or a denied process) get the BATCH row, also the processes that only wait in between, such
   as `gcc`. They are restored 5 s after the last BATCH job has ended.
8. A new child of a changed process gets a record: its own settings are worked out from those of its
   parent. A process without a known parent that is in the `headroom` cgroup gets the usual settings
   as its own (nice 0, SCHED_OTHER, root cgroup).
9. Choose the treatment (SPEC F4): none if the optimizer is disabled or the process is denied, boost
   for the foreground, demotion for BATCH. A process without a class keeps a demotion that it has
   inherited. If the treatment differs from the one in effect:
   1. read the settings of all threads that are not known yet;
   2. write the state file with the records of all changed processes (like the journal of a file
      system: first note how it was, then change it);
   3. change every thread: `hr_sched_setattr` if the policy changes (it sets the nice value as well),
      otherwise `setpriority`, and `sched_setaffinity`. Repeat until a pass changes nothing.
      A value that is not what the daemon has set is left alone;
   4. move the process into the group last, or out of it first. So a child that is forked in between
      never sits in the group without being recognisable as changed.
   In `--dry-run`, log instead.
10. Forget the processes that have exited. If one has only been missed by the sampler, it gets its own
    settings back first. After a restore the record stays for 5 ticks, for children that show up late.
11. With `--json`, write one JSON line (section 6).

Switching between a dry run and the real thing: the engine first takes everything back, until three
snapshots in a row show nothing left to do. Then the policy engine is replaced by a new one, because a
dry run has no lock, no cgroup and no state file. If the real one cannot start (another daemon is at
work), the dry run goes on.

Sampling cost (keeps a tick under 2 ms): opening a file costs several times more than one plain
system call. `sampler.c` therefore decides what is worth reading, and `procread.c` reads it:
- **Who ran?** The CPU-time clock of every known process tells (`clock_gettime`, one call each; the clock
  also covers threads that have exited).
- **Full readings** (`stat`, `schedstat`, `status`) only for new processes, for processes that used
  at least 1% of a CPU since their last one, and for every process once in 10 s (spread over the
  ticks), which catches outside changes such as `renice`. In between, a sample repeats the last full
  reading with `detailed = false`, and the classifier skips it.
- **Steady processes** rest on every second tick: a process that has been busy for 10 ticks is then not
  read, and one that has slept for 10 ticks is not even asked whether it ran. What they do rarely
  changes, so this halves the cost. A process that wakes up is noticed one tick later, and a class
  change takes up to 1.2 s instead of 0.6 s.
- **The load of the CPUs** (`/proc/stat`, PSI) is only read for `--dump` and once a second for the GUI.
  The kernel goes through the counters of all interrupts to write `/proc/stat`, which makes it the most
  expensive file of all.
- **Files stay open** for processes that are read on every tick, up to 400 files in total. Such a
  file belongs to the process, not to the PID: after an exit, reading it fails even if the PID has a
  new owner.
- **New processes** are looked for among the PIDs handed out since the last two ticks. The kernel
  hands them out in increasing order, and `/proc/loadavg` shows the last one. `/proc` itself is
  listed only once in 10 s, when there are more than 200 new PIDs, or when the PID counter has
  started again from the bottom; in that case everything is read again, because an old PID can have
  a new owner.

A process with several threads that ran is summed over `/proc/[pid]/task/*` (`schedstat` for each
thread, `status` for the threads that ran); the last counters of threads that exit are kept, so the
sums never go down. Kernel threads are recognised by their flag and not read again.

## 6. IPC protocol (`--json`: JSON lines on stdout, commands on stdin)
One line per sample (the line breaks here are only for reading):
```json
{"t":1734150000.123,"mode":"full","enabled":true,"dry_run":false,"period_ms":200,"fg_pid":4242,
 "reserved_cpu":-1,"dropped":0,"skipped":0,"changes":10,"overhead_pct":0.85,
 "psi_cpu_avg10":12.30,"cpus":[87.1,90.2,15.0,88.0],"full":true,
 "procs":[{"pid":4242,"comm":"firefox","cls":"INTERACTIVE","fg":true,"spawner":false,"denied":false,
           "cpu":12.5,"run":14.0,"tau_ms":1.80,"vol_ratio":0.97,"nice":-5,"policy":"OTHER",
           "cpu_last":2,"act":"boost"}]}
```
- `full`: once a second a line contains **all** processes, the load of the CPUs and the CPU pressure. In
  between it contains only the processes with news (read in full in this tick, or with another class)
  and neither `cpus` nor `psi_cpu_avg10`. The reader keeps what it already knows. That saves more than
  half of the cost of the output.
- `mode`: `full` or `user` (section 7). `enabled`: what was ordered. `dry_run`: what is the case now.
- `act`: what the daemon does with the process: `boost`, `demote`, or empty for its own settings. `nice`
  and `policy` are read from the kernel after every change.
- `cpu` and `run`: CPU share and runnable share in percent of one CPU. `vol_ratio` from 0 to 1.
- `changes`: system calls so far that changed the scheduling of a thread.
- `overhead_pct`: CPU time of the whole daemon (`getrusage`) in percent of one CPU, over the last 5 s or
  a little more; `null` in the first 5 s.
- `dropped`: snapshots that the policy thread was too slow for. `skipped`: lines that nobody read.

**A GUI that hangs** must not stop the daemon. Before every write it asks how much is still unread in
the pipe. If the line might not fit, it is skipped. The pipe is enlarged to 1 MiB, which is room for
several seconds of output.

**Commands**, one per line: `enable`, `disable`, `dryrun on|off`, `fg <pid>` (0: none), `period <ms>` (10 to
10000), `quit`. The end of stdin counts as `quit`, so the daemon cleans up even after a crash of the GUI.
With `--disabled` it starts switched off, as if `disable` had been sent before the first sample: so the
user of the GUI first sees the system as it is.
Without `--json` nothing is read from stdin: a background job that reads from its terminal is
stopped by the kernel, and `/dev/null` would end the daemon at once.

Errors go to stderr as `{"error":"...","errno":3,"pid":123}`, so stdout stays parseable. Other messages
on stderr are plain text.

**The web page** (added on 2026-12-19, docs/WEB_API.md) is a second front end for the same pipes. The web
bridge `gui/headroom_web` runs the GUI's classes without a window (QtCore only): the daemon client, the
foreground app, the probe, the load and the demo. Its Qt thread is the only producer of events. A hub
keeps the newest state and gives every page that listens a bounded queue of its own (producer-consumer,
one mutex); each page's HTTP thread is a consumer that sends Server-Sent Events, and a page that stops
reading is dropped, so it never holds up the producer. Requests from the HTTP threads reach the Qt thread
through a queued signal and wait for its answer. The bridge listens on 127.0.0.1 only, checks Host and
Origin and takes only JSON, so other web sites in the same browser cannot use it. Like the window, it
never changes a priority itself; when it ends (Ctrl+C, SIGTERM, the end of its SSH session), it stops the
probe, the load and the daemon, and the daemon restores every process.

## 7. Privileges
- **Full mode** (root, or CAP_SYS_NICE, which `capget` tells): everything. Only root uses a cgroup.
- **User mode**: can only raise nice of own processes and cannot lower it back (kernel rule without
  CAP_SYS_NICE unless RLIMIT_NICE allows it). So in user mode the daemon only demotes BATCH jobs
  (IDLE is a label only) and warns that restore is partial: policy and affinity come back, the nice
  value stays. This is a real OS constraint worth a paragraph in the report.
- The lock and state file live in `/run/headroom/` in full mode and in
  `$XDG_RUNTIME_DIR/headroom/` in user mode (both are tmpfs, so a reboot clears them, which is
  right: after a reboot there is nothing left to restore).
- The GUI launches the daemon with `sudo -n` or `pkexec` and talks to it through the two pipes. The
  socket `/run/headroom.sock` from the first plan was optional and has been left out: one way to talk
  to the daemon is enough.

## 8. Design decisions to keep (and why)
- **User-space first, kernel later**: safe to crash, easy to demo; sched_ext is the stretch.
- **Pure parsing/classification split from I/O**: unit-testable with fixture files.
- **Hysteresis**: avoids priority ping-pong, which would itself add scheduling overhead.
- **Diff-based apply**: only call a setter when the target value changes; keeps syscall count and
  overhead low (measure syscalls per second and report it).
- **Never real-time policies**: an RT bug can freeze the machine; the gain must come from fair-class
  tuning only. Threads that are already real-time (e.g. an audio server's) are left alone.
- **Burst per voluntary switch, demand = run + wait**: under load EEVDF preempts every task every
  few ms, so time per timeslice cannot tell a CPU hog from an interactive task. CPU time per
  voluntary block (the textbook Ch5 burst) and run-queue wait time can.
- **Whole process, every thread**: per-PID procfs files and the setter syscalls cover one thread
  only; summing over `task/*` and applying to every TID avoids half-tuned multithreaded programs.
- **First label at once, hysteresis only for changes, spawners**: catches short jobs; `fork()`
  inheritance (Ch3) covers jobs too short to be seen at all.
- **Only the foreground and batch jobs are changed**: demoting the few processes that use the CPU has
  the same effect as boosting all others, with far fewer changes to undo. Measured once with and
  without groups for the interactive processes: no difference.
- **Changes are relative to the own value**: the nice values that users and programs have chosen keep
  their meaning, and undoing a change is the same operation backwards.
- **The user has the last word**: only what still has the value that the daemon set is taken back.
- **Originals go to disk before the change**: whenever the daemon is killed, the file knows more than
  has been changed, never less.
- **One file with setters** (`schedctl.c`): it refuses real-time policies, PID 1 and the daemon itself,
  whatever goes wrong above it.
- **IDLE is a label, core reservation is off by default**: demoting idle processes gains nothing
  and can stall the desktop; reserving a core costs up to 1/N of batch throughput.
- **(pid, starttime) identity and a state file**: a recycled PID is never "restored", and a
  crashed daemon's changes can still be undone with `--restore`.
- **Incremental sampling**: the files are read only for processes that ran, which their CPU-time
  clocks tell cheaply; this keeps the daemon under 1% of a core.
- **A time stamp per process, not per snapshot**: under load the sampler itself gets preempted in the
  middle of a walk, so two processes of one snapshot can be read tens of ms apart.
