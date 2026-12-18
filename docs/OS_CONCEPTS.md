# OS concepts and system calls in Headroom

Chapters refer to Silberschatz, Galvin, Gagne: *Operating System Concepts*, 10th edition. The code
comments name the same chapters (search for `Ch3`, `Ch4`, `Ch5`, `Ch6`).

## Concepts

| Concept | Chapter | Where | What the code does |
|---|---|---|---|
| Process control block | 3 | `daemon/procparse.c`: `procparse_stat`; `include/hr_types.h`: `proc_sample_t` | Reads the scheduling part of each process's PCB, as the kernel prints it in `/proc/[pid]/stat`, `schedstat` and `status`. |
| Process states | 3 | `daemon/classifier.c`: `measure`, `count_idle_tick` | A process in state D (waiting for a disk) counts as I/O-bound; one that sleeps for long counts as IDLE. |
| Process creation and the process tree | 3 | `daemon/classifier.c`: `find_spawner`, `credit_ancestors`; `daemon/policy.c`: `adopt` | `fork()` copies the scheduling settings, so a child of a demoted process is demoted, too; a parent that forks many CPU-bound children is treated like them. |
| `fork`, `exec`, `wait`, pipes | 3 | `tools/stressgen.c`: `start_workers`, `exec_worker`, `collect`, `reap` | The load generator forks its workers, each replaces itself with `execve`, sends its result through a pipe, and is collected with `waitpid`. |
| Interprocess communication | 3 | `daemon/ipc.c`: `stream_write`, `ipc_read_commands`; `gui/headroom_gui/daemon_client.py` | The GUI and the daemon talk through pipes: one JSON line per sample one way, commands the other way. |
| Threads | 4 | `daemon/engine.c`: `start_thread`, `sampler_main`, `policy_main`, `ipc_main` | Four threads: main (signals), sampler (producer), policy (consumer), and IPC (reads commands). |
| Threads of a process | 4 | `daemon/procread.c`: `read_threads`; `daemon/change.c`: `list_threads`, `change_threads` | The CPU time of a process is summed over its threads, and every thread gets the new settings (Linux schedules threads, not processes). |
| Signals and threads | 4 | `daemon/engine.c`: `catch_signals`, `on_signal`, `run` | All threads block the signals; only the main thread receives them, in `sigsuspend`. The handler only sets a flag. |
| Thread cancellation | 4 | `daemon/engine.c`: `stop_threads` | Waiting threads are cancelled only at the three calls that can block, never while they hold the mutex or have done half of a change. |
| CPU burst prediction (exponential average) | 5 | `daemon/classifier.c`: `update_burst` | `tau(n+1) = a * t(n) + (1 - a) * tau(n)`, as in shortest-job-first: the predicted length of the next CPU burst. |
| CPU-bound and I/O-bound processes | 5 | `daemon/classifier.c`: `candidate`, `decide` | INTERACTIVE, BATCH, IO_BOUND or IDLE from the burst length, the share of voluntary context switches and the CPU share; a class changes only after several samples agree (hysteresis). |
| Priorities | 5 | `daemon/schedctl.c`: `schedctl_set`; `daemon/policy.c`: `choose`, `demoted` | Nice +10 for batch jobs, -5 for the foreground app, relative to each thread's own value. |
| Scheduling policies | 5 | `include/hr_sched_attr.h`: `hr_sched_setattr`; `daemon/schedctl.c` | Batch jobs get `SCHED_BATCH`. Real-time policies are never used by the daemon. |
| Proportional share | 5 | `daemon/cgroup.c`: `cgroup_open`, `cgroup_take`, `cgroup_give_back` | Batch jobs go into the cgroup v2 group `/headroom` with `cpu.weight` 10 (default 100). |
| Processor affinity, multicore | 5 | `daemon/policy.c`: `choose_reserved_cpu`; `daemon/schedctl.c` | With `--reserve-core`, batch jobs stay off the CPU on which the foreground app ran last. |
| Scheduling criteria: waiting and response time | 5 | `tools/latprobe.c`: `probe`, `run_queue_wait_ns` | The probe measures how late each frame starts and how long it waited in the run queue. |
| Bounded buffer (producer and consumer) | 6 | `daemon/ringbuf.c`: `ringbuf_put`, `ringbuf_take`, `wait_for_room` | A mutex and two condition variables (`not_empty`, `not_full`); every wait is a loop. If the consumer is too slow, the oldest snapshot is dropped and counted. |
| Atomic variables | 6 | `daemon/engine.c` (`controls`), `daemon/ipc.c`: `ipc_command` | The settings that commands change (enabled, dry run, foreground PID, period) are atomics, read by the other threads without a lock. |
| Mutual exclusion between processes | 6 | `daemon/statefile.c`: `statefile_lock` | `flock` on a lock file: only one daemon at a time. |
| Waiting without busy loops | 5, 6 | `daemon/sampler.c`: `sampler_wait` | `clock_nanosleep` with an absolute deadline (`TIMER_ABSTIME`), so the period does not drift. |
| Crash safety | | `daemon/statefile.c`: `statefile_write`; `daemon/policy.c`: `save_originals`, `undo_leftovers` | The original settings are written to a new file that then replaces the old one (`rename`), before any change. After a crash, `headroomd --restore` undoes the changes. |

## System calls

Checked with `strace -f -c` on the daemon as root, with a load, the GUI's commands, `--json` (stdout
a pipe) and once with `--reserve-core` (18 Dec 2026). `sched_setattr` and `sched_getattr` have no
wrapper in glibc 2.39: they are called with `syscall(SYS_sched_setattr, ...)`.

| System call | Purpose | Where |
|---|---|---|
| `openat`, `pread64`, `read`, `close`, `getdents64`, `fstat` | Read `/proc/[pid]/stat`, `schedstat`, `status`, `/proc/stat`, `/proc/pressure/cpu`; list `/proc` and `/proc/[pid]/task` | `daemon/procread.c`, `daemon/sampler.c` |
| `clock_gettime`, `clock_getres` | Time stamps; the CPU-time clock of a process (`clock_getcpuclockid`) | `daemon/procread.c`, `daemon/util.c` |
| `clock_nanosleep` | Sleep until the next sample (absolute deadline) | `daemon/sampler.c`: `sampler_wait` |
| `sched_getattr`, `sched_setattr` | Read and set a thread's policy (`SCHED_OTHER`/`SCHED_BATCH`) and nice value | `daemon/schedctl.c` |
| `setpriority` | Set the nice value of a thread | `daemon/schedctl.c`: `schedctl_set` |
| `sched_getaffinity`, `sched_setaffinity` | Save and set the CPUs a thread may use (`--reserve-core`) | `daemon/schedctl.c`, `daemon/change.c` |
| `capget`, `geteuid` | Is it root or has it `CAP_SYS_NICE`? (full mode or user mode) | `daemon/schedctl.c`: `schedctl_can_raise`, `daemon/policy.c` |
| `mkdir`, `rmdir`, `openat` + `write` | Create and remove the cgroup `/headroom`, write `cpu.weight`, `cgroup.procs`, `cgroup.subtree_control` | `daemon/cgroup.c` |
| `clone3`, `futex` | Threads (`pthread_create`), mutex and condition variables | `daemon/engine.c`, `daemon/ringbuf.c` |
| `rt_sigaction`, `rt_sigprocmask`, `rt_sigsuspend`, `kill` | Catch SIGINT, SIGTERM, SIGHUP, SIGQUIT and ignore SIGPIPE; block them in the other threads; wait for them; a thread that fails asks the main thread to end | `daemon/engine.c` |
| `getrusage` | The daemon's own CPU time (overhead) | `daemon/engine.c`: `cpu_time_used` |
| `flock`, `rename`, `unlink` | Single instance, state file replaced in one step, removed at a clean end | `daemon/statefile.c` |
| `ioctl(FIONREAD)`, `fcntl(F_SETPIPE_SZ)`, `write` | How much of the pipe to the GUI is still unread; a bigger pipe; the JSON lines | `daemon/ipc.c` |
| `readlink` | Find `config/headroom.conf` next to the program (`/proc/self/exe`) | `daemon/main.c` |

The measurement tools use: `clock_nanosleep`, `clock_gettime` and `sigaction` (`latprobe`); `fork`,
`execve`, `pipe`, `waitpid`, `kill` and `prctl(PR_SET_PDEATHSIG)` (`stressgen`). The `floor` mode of
the benchmark switches the probe to SCHED_FIFO with `chrt --fifo --pid`; the daemon itself never uses
a real-time policy.
