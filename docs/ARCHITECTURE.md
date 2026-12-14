# SchedPilot: Architecture

## 1. Big picture
```
 +-------------------- user space ---------------------------------------------+
 |                                                                             |
 |  PyQt6 GUI (gui/)                  bench/run_bench.py                       |
 |   | spawns daemon via pkexec/sudo   | runs scenarios A/B, collects CSVs      |
 |   | stdin: commands                 |                                        |
 |   v stdout: JSON lines (pipe)       v                                        |
 |  +------------------- schedpilotd (C, pthreads) ------------------------+    |
 |  |  [sampler thread] --snapshots--> [ring buffer] --> [policy thread]   |    |
 |  |   reads /proc every period        mutex + 2 condvars   classify,     |    |
 |  |                                    (producer-consumer) apply,        |    |
 |  |                                                         publish     |    |
 |  |  [ipc thread] reads stdin commands, sets atomic flags                |    |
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
schedpilot/
  CLAUDE.md  README.md  Makefile  LICENSE
  config/schedpilot.conf          # thresholds, deny list, weights (key = value)
  include/                        # public headers
    sp_types.h                    # proc_sample_t, proc_state_t, class enum
    sp_sched_attr.h               # struct sched_attr + syscall wrappers
  daemon/
    main.c                        # args, signals, thread start/stop
    sampler.c/.h                  # procfs readers (pure parsing split from I/O)
    procparse.c/.h                # parse stat/schedstat/status text -> struct (unit tested)
    classifier.c/.h               # EMA, features, hysteresis (pure, unit tested)
    policy.c/.h                   # syscall setters, save/restore table
    cgroup.c/.h                   # cgroup v2 slice setup, move pid, teardown
    ringbuf.c/.h                  # bounded buffer, mutex + condvars
    proctable.c/.h                # hash map pid -> proc_state_t
    ipc.c/.h                      # JSON line writer, command reader
    config.c/.h                   # config file parser
    log.c/.h
  tools/
    latprobe.c                    # interactive latency probe
    stressgen.c                   # deterministic CPU/IO background load
  tests/
    fixtures/proc/...             # captured /proc files for parser tests
    test_procparse.c test_classifier.c test_ringbuf.c test_config.c
  bench/
    run_bench.py  plot.py  scenarios.yaml
    results/<timestamp>/...       # raw CSV + summary.json + figures
  gui/schedpilot_gui/
    __main__.py  app.py  daemon_client.py  models.py
    views/process_table.py  views/latency_plot.py  views/bench_view.py  views/system_panel.py
    fg_detect.py                  # X11 active window -> pid
  scx/                            # stretch: sched_ext BPF scheduler
  docs/  (SPEC, ARCHITECTURE, PLAN, BENCHMARKING, PROGRESS, REPORT_OUTLINE, DEMO_SCRIPT)
```

## 3. Core data structures
```c
typedef enum { SP_CLASS_UNKNOWN, SP_CLASS_INTERACTIVE, SP_CLASS_BATCH,
               SP_CLASS_IO_BOUND, SP_CLASS_IDLE } sp_class_t;

typedef struct {               /* one raw reading of one task, like a slice of its PCB */
    pid_t pid, ppid;
    char comm[16];
    char state;                /* R S D Z T ... */
    unsigned long flags;       /* PF_KTHREAD = 0x00200000 */
    unsigned long long utime, stime;          /* clock ticks */
    unsigned long long run_ns, wait_ns, slices; /* schedstat */
    unsigned long long vol_cs, nonvol_cs;
    int nice, policy, processor;
} proc_sample_t;

typedef struct {               /* what the daemon remembers between samples */
    proc_sample_t last;
    double tau_burst_ms;       /* Ch5 exponential average */
    double cpu_share, vol_ratio, d_state_share;
    sp_class_t cls, pending_cls; int pending_count;   /* hysteresis */
    bool is_fg, touched;
    struct { int nice, policy; cpu_set_t affinity; char cgroup[256]; } original;
    struct { int nice, policy; bool affinity_limited; const char *group; } applied;
} proc_state_t;
```
Snapshot = array of `proc_sample_t` for all PIDs + `/proc/stat` totals + PSI + timestamp.

## 4. Threads and synchronization (Ch4, Ch6)
| Thread | Does | Shares |
|---|---|---|
| main | parse args, install `sigaction` handlers, start/join threads, final restore | `atomic_bool g_running` |
| sampler (producer) | `clock_nanosleep(TIMER_ABSTIME)` loop; builds a snapshot; pushes to ring buffer | ring buffer |
| policy (consumer) | pops snapshot, updates proc table, classifies, applies policy diffs, emits JSON | ring buffer, proc table (owned) |
| ipc | blocking `read` on stdin, parses commands, sets atomics (`g_enabled`, `g_fg_pid`, `g_period_ms`) | atomics |

Ring buffer: capacity 4 snapshots, `pthread_mutex_t` + `not_full`/`not_empty` condition variables.
If the consumer falls behind, the producer drops the oldest snapshot (counted and reported),
so sampling never blocks. This is the classic bounded-buffer problem; say so in comments and report.

Signal handling: handlers only set `g_running = false`; all cleanup runs in main after joins
(async-signal-safe). Restore order: move PIDs back to original cgroups, restore affinity, policy, nice,
then remove the `schedpilot.slice` groups.

## 5. Per-tick algorithm (policy thread)
1. For each PID in snapshot: find or create `proc_state_t`; skip if denied (PID 1, kthread, self,
   GUI PID, deny list).
2. Compute deltas against `last`: `d_run`, `d_slices`, `d_vol`, `d_nonvol`, CPU share =
   `d_run / (period_ns)`. Burst `t = d_run / max(d_slices,1)`.
3. `tau = a*t + (1-a)*tau`.
4. Candidate class from rules (thresholds from config, defaults):
   - IDLE: cpu_share < 1% for 5 s;
   - IO_BOUND: d_state_share > 30%;
   - BATCH: cpu_share > 60% and tau > 8 ms and vol_ratio < 0.5;
   - INTERACTIVE: otherwise if it ran at all (short bursts, mostly voluntary switches).
   FOREGROUND flag overrides to INTERACTIVE and boosts.
5. Hysteresis: commit the new class only after 3 equal candidate readings.
6. If committed class differs from applied settings and optimizer is enabled: save originals
   (first time only), then apply the class row from SPEC F4. In `--dry-run`, log instead.
7. Remove states for PIDs that vanished (no restore needed, they are gone).
8. Emit one JSON line.

## 6. IPC protocol (JSON lines on stdout)
```json
{"t":1734150000.123,"mode":"full","enabled":true,"dry_run":false,"period_ms":200,
 "overhead_pct":0.4,"dropped":0,"psi_cpu_avg10":12.3,"cpus":[87.1,90.2,15.0,88.0],
 "fg_pid":4242,"reserved_cpu":2,
 "procs":[{"pid":4242,"comm":"firefox","cls":"INTERACTIVE","fg":true,"cpu":12.5,
           "tau_ms":1.8,"nice":-5,"policy":"OTHER","cpu_last":2,"group":"fg"}]}
```
Commands on stdin, one per line: `enable`, `disable`, `dryrun on|off`, `fg <pid>`, `period <ms>`, `quit`.
Errors go to stderr as `{"error":"...","errno":3,"pid":123}` so stdout stays parseable.

## 7. Privileges
- **Full mode** (root or CAP_SYS_NICE + write access to the cgroup tree): everything.
- **User mode**: can only raise nice of own processes and cannot lower it back (kernel rule without
  CAP_SYS_NICE unless RLIMIT_NICE allows it). So in user mode the daemon only demotes BATCH/IDLE jobs
  and warns that restore is partial. This is a real OS constraint worth a paragraph in the report.
- GUI launches the daemon with `pkexec` (or the user starts it with sudo and the GUI attaches to
  `/run/schedpilot.sock`).

## 8. Design decisions to keep (and why)
- **User-space first, kernel later**: safe to crash, easy to demo; sched_ext is the stretch.
- **Pure parsing/classification split from I/O**: unit-testable with fixture files.
- **Hysteresis**: avoids priority ping-pong, which would itself add scheduling overhead.
- **Diff-based apply**: only call a setter when the target value changes; keeps syscall count and
  overhead low (measure syscalls per second and report it).
- **Never real-time policies**: an RT bug can freeze the machine; the gain must come from fair-class
  tuning only.
