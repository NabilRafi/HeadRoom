# Headroom: keep the foreground app smooth under heavy load

*CSE323 Operating Systems project by Mohammad Nabil Ferdous (NSU ID 2423275042)*

> A workload-aware CPU scheduling optimizer for Linux. It watches every process, learns which ones are
> interactive and which are heavy background jobs, and retunes the kernel scheduler live with real
> system calls. **Under full CPU load the p99 lateness of an interactive program fell by 37% and its
> p99 wait for a CPU by 60%, while the background work lost 1.1% of its throughput.**

**Video demo** (4:57, in my voice): what Headroom does, a live demo, the results and its highlights.

https://github.com/user-attachments/assets/cb54b145-477d-4999-a9d9-7fea468c1ff7

*The same video is in this repository: [docs/video/headroom-demo.mp4](docs/video/headroom-demo.mp4).*

![The GUI during the live demo](docs/img/gui.png)

*The GUI during its live demo: the workers are demoted (nice 10, SCHED_BATCH), the probe is the foreground
app and boosted, and its wait for a CPU (upper graph) drops when Headroom is switched on (blue area). The
numbers in this picture come from
[bench/results/live-20261218-152348](bench/results/live-20261218-152348/); the Mac was in use, which
causes the peaks of the lower graph.*

## What makes Headroom stand out

| | What is special | The proof |
|---|---|---|
| **It learns** | No list of program names to maintain, unlike rule-based tools such as ananicy. It predicts the next CPU burst of every process with the exponential average of shortest-job-first scheduling (Silberschatz, Ch5) and classifies it by its behaviour. | A new CPU-bound job is demoted after 0.16 s (median of 20 trials). All 69 compiler processes of a `make -j8` were BATCH from their first class. |
| **It is real** | It retunes the live Linux scheduler with real system calls: `setpriority`, `sched_setattr` (`SCHED_BATCH`), cgroup v2 `cpu.weight`, optionally `sched_setaffinity`. No simulation. | Every call checked with `strace`: [docs/OS_CONCEPTS.md](docs/OS_CONCEPTS.md). |
| **It is measured against the best possible** | Every result is compared with the same program at real-time priority, which nothing can delay. So the benchmark shows how much of the delay that a scheduler *can* remove Headroom removes. | p99 lateness -37%, where the best possible is -44%: Headroom removes 85% of the removable delay. |
| **It never leaves the system changed** | It saves the nice value, policy, CPUs and cgroup of each thread before its first change, and gives them back on exit, on a signal, when switched off, and after `kill -9` (`--restore`). It never touches PID 1 or kernel threads and never uses a real-time policy. | `scripts/verify_restore.sh`: all 435 threads of the machine had their original settings again, after SIGTERM and after SIGKILL. |
| **It is light** | The sampler sleeps to absolute deadlines and reads the files of a process only if it ran. | 0.57% of one CPU under full load, while the background work loses only 1.1%. |
| **It is honest** | Metrics fixed before the optimizer existed, 285 alternating runs, every raw frame in this repository, and the one missed target reported as missed. | [bench/results/final](bench/results/final/) and its [tables.md](bench/results/final/tables.md). |
| **You can watch it work** | A desktop app and a web page show every process and its class live, and run a one-click A/B demo that saves its own CSV file. | The web page below; `bench/results/live-*`. |

| Skill | Where it shows |
|---|---|
| Linux systems programming in C | `setpriority`, `sched_setattr`, `sched_setaffinity` and cgroup v2 on live processes; parsing `/proc`; a lock file and a crash-safe state file |
| Concurrency | 4 threads, a bounded buffer with one mutex and two condition variables, checked with ThreadSanitizer |
| Experiment design | metrics fixed before the optimizer existed, 285 alternating runs, medians with ranges, a measured best case |
| Safety engineering | a safety audit of the daemon, restore after `kill -9`, never PID 1, kernel threads or real-time policies |
| User interfaces | a PyQt6 desktop app and a web page with live graphs, a sortable process table and a one-click A/B demo |
| Testing | 12 C test programs and 58 pytest test functions, also run under ASan, UBSan, ThreadSanitizer and valgrind |
| Working across machines | edited on a Mac; built, tested and measured in an Ubuntu VM through a one-command SSH workflow |

## The headline result

Background load: 2 CPU-bound jobs per CPU (`loaded`). The interactive program is `latprobe`, which wants
to draw a frame every 5 ms. Median of 15 runs of 20 s each; all raw data in
[bench/results/final](bench/results/final/) ([tables.md](bench/results/final/tables.md)).

| | Linux default (EEVDF) | Headroom | Change | Best possible¹ |
|---|---|---|---|---|
| Lateness of a frame, p99 | 28.7 ms | 18.1 ms | **-37%** | 16.1 ms |
| Wait in the run queue, p99 | 12.1 ms | 4.9 ms | **-60%** | 0.17 ms |
| Missed frames (more than 5 ms late) | 43.0% | 32.7% | -10.3 points | 32.4% |
| Background throughput | 3381 units/s | 3343 units/s | **-1.1%** | |
| Daemon overhead | | 0.57% of one CPU | | |
| Reaction to a new background job | | median 0.16 s, at most 0.41 s | | |

¹ The probe at real-time priority (SCHED_FIFO) with Headroom off: no process can delay it, so this is
the best any scheduler can do on this machine. The 16 ms that remain come from the host: the numbers
were measured in a virtual machine on a MacBook, and macOS sometimes takes the CPU away from the whole
VM. Of the delay that a scheduler can remove (28.7 down to 16.1 ms), Headroom removes 85%.

![Lateness and run-queue wait under full load](bench/results/final/figures/percentiles.png)

Our target was a p99 at least 50% lower. In this setup no scheduler could reach it (the floor allows
-44%), so the target was missed; the other three targets (throughput loss under 10%, overhead under 1%,
reaction under 2 s) were met. See [docs/REPORT_DATA.md](docs/REPORT_DATA.md).

## The problem

Linux's fair scheduler does not know which app you are looking at. A compile in the background and your
video call get the same treatment, so the call stutters. Fixing it by hand with `nice`, `chrt` and
`taskset` is tedious, and goes stale as soon as the workload changes.

## How it works

1. **Observe.** Every 200 ms the daemon reads `/proc/[pid]/stat`, `schedstat` and `status` of every
   process: the scheduling part of its process control block.
2. **Predict.** It estimates the next CPU burst of each process with an exponential average,
   `tau(n+1) = a * t(n) + (1 - a) * tau(n)`, as in shortest-job-first scheduling.
3. **Classify.** INTERACTIVE, BATCH, IO_BOUND or IDLE, from the burst length, voluntary context switches
   and CPU share, with hysteresis so that classes do not flap. The app in the active X11 window is the
   foreground app.
4. **Act.** Batch jobs get nice +10, `SCHED_BATCH` (`sched_setattr`) and a cgroup v2 group with
   `cpu.weight` 10; the foreground app gets nice -5 (`setpriority`). Optionally `sched_setaffinity` keeps
   one CPU free for it (`--reserve-core`). Real-time policies are never used.
5. **Restore.** The original settings of every thread are saved before the first change, and given back
   on exit, on a signal, or when the optimizer is switched off. After a crash, `headroomd --restore`
   does it.

```mermaid
flowchart LR
  K["Linux kernel<br/>EEVDF scheduler, cgroup v2"] -- "/proc/[pid]/stat, schedstat, status" --> S
  subgraph D["headroomd (C, 4 threads)"]
    S["sampler thread<br/>a snapshot every 200 ms"] -- snapshots --> B["bounded buffer<br/>mutex + 2 condition variables"]
    B --> P["policy thread<br/>classify, act"]
    I["IPC thread<br/>reads commands"]
  end
  P -- "setpriority, sched_setattr,<br/>sched_setaffinity, cpu.weight" --> K
  P -- "one JSON line per sample" --> G["GUI (PyQt6)"]
  G -- "enable, disable, fg PID, ..." --> I
```

## OS concepts and system calls

| Concept | Where |
|---|---|
| Process control block, process states, `fork`/`exec`/`wait`, pipes (Ch3) | `daemon/procparse.c`, `daemon/classifier.c`, `tools/stressgen.c`, `daemon/ipc.c` |
| Threads, signals in a threaded program, cancellation (Ch4) | `daemon/engine.c`, `daemon/procread.c` |
| CPU burst prediction, CPU-bound and I/O-bound, priorities, policies, affinity, proportional share (Ch5) | `daemon/classifier.c`, `daemon/policy.c`, `daemon/schedctl.c`, `daemon/cgroup.c` |
| Bounded buffer with a mutex and two condition variables, atomics, `flock` (Ch6) | `daemon/ringbuf.c`, `daemon/engine.c`, `daemon/statefile.c` |

System calls (checked with `strace`): `setpriority`, `sched_setattr`, `sched_getattr`,
`sched_setaffinity`, `sched_getaffinity`, `clock_nanosleep`, `clock_gettime`, `openat`, `pread64`,
`getdents64`, `mkdir`, `rmdir`, `write` (cgroup files), `clone3`, `futex`, `rt_sigaction`,
`rt_sigprocmask`, `rt_sigsuspend`, `kill`, `getrusage`, `capget`, `flock`, `rename`, `ioctl(FIONREAD)`,
`fcntl(F_SETPIPE_SZ)`; in the tools also `fork`, `execve`, `pipe`, `waitpid`, `prctl`. The full table
with the purpose and the file of each: [docs/OS_CONCEPTS.md](docs/OS_CONCEPTS.md).

## Quick start

Ubuntu 24.04 with cgroup v2 and at least 4 CPUs, natively or in a VM (x86_64 or aarch64); not in Docker
or WSL.

```bash
git clone https://github.com/NabilRafi/HeadRoom.git headroom && cd headroom
./scripts/check_env.sh && ./scripts/install_deps.sh
make && make test
./build/headroomd --dump                        # all processes with their classes, no root needed
sudo ./build/headroomd --dry-run --verbose      # what it would do, without changing anything
sudo ./build/headroomd                          # the real thing, until Ctrl+C
cd gui && ../.venv/bin/python -m headroom_gui   # the GUI; press "Run live demo"
cd gui && ../.venv/bin/python -m headroom_web   # or the web page: open http://localhost:8323
```

The GUI starts the daemon itself, with `sudo -n` or `pkexec` (full mode). Without root the daemon runs in
user mode: it can only lower the priority of your own processes.

| The process table, optimizer off | The live demo, Headroom on |
|---|---|
| ![Live tab with the optimizer off](docs/img/gui-processes.png) | ![Live demo: the load demoted, the probe boosted](docs/img/gui-demo-headroom-on.png) |
| **The demo's result, with its CSV** | **The Benchmark tab** |
| ![The result line after the demo](docs/img/gui-demo-result.png) | ![The Benchmark tab with the official results](docs/img/gui-benchmark.png) |

*The desktop app in the Xubuntu VM on 20 Dec. The demo's numbers come from
[bench/results/live-20261220-204857](bench/results/live-20261220-204857/): the p99 wait for a CPU fell
from 16.6 to 3.5 ms. The screen was on and the Mac in use, so the lateness was high. The Benchmark tab
shows the official results.*

The web page does the same as the window, through a small bridge with the same Python classes
(`gui/headroom_web/`, [WEB_API](docs/WEB_API.md)). With the VM on a Mac, `scripts/web_gui.sh` shows it in
the Mac's browser: it starts the bridge in the VM over SSH and forwards its port.

![The web page during its live demo](docs/img/web.png)

*The web page during its live demo: 20 s of Linux as it is (orange), then 20 s with Headroom on (blue
band). The numbers come from [bench/results/live-20261220-115639](bench/results/live-20261220-115639/).
The Mac was overloaded at the time (load average 10 to 24, most of its swap in use), which causes the
high peaks; the p99 wait for a CPU still fell from 40.8 to 4.2 ms.*

## Reproduce the benchmark

```bash
sudo -v                                              # the benchmark uses sudo without a password prompt
.venv/bin/python bench/run_bench.py --plan quick     # the main figure, about 7 minutes
.venv/bin/python bench/run_bench.py --plan final     # every number above, about 2 hours
.venv/bin/python bench/plot.py bench/results/<run id>
```

`run_bench.py` writes every frame of the probe to CSV files, with a description of the machine
(`env.json`); `plot.py` makes all figures and tables from them. Leave the machine alone while it runs.
How the numbers are made: [docs/BENCHMARKING.md](docs/BENCHMARKING.md).

## Which part helps?

![What each setting adds, and what it costs](bench/results/final/figures/parts.png)

The nice values bring most of the gain; `SCHED_BATCH` and the cgroup weight change the p99 lateness by
less than the runs vary, but the cgroup weight still lowers the p99 wait in the run queue (6.7 to 4.9 ms).
A reserved CPU gives the lowest latency of all, but costs a quarter of the background work, so it is
off by default.

Switching the optimizer on during a run lowers the wait in the run queue within the first second:

![The optimizer switched off and on during one run](bench/results/final/figures/timeline.png)

In the other scenarios (two CPU-bound jobs per CPU with one CPU left to the host, compiling, and CPU-bound
jobs mixed with file I/O), Headroom also ends within 2 ms of the best possible value, and on an idle
machine it changes nothing:

![Five kinds of background load](bench/results/final/figures/scenarios.png)

## Limitations

- Measured only in a virtual machine on a laptop whose CPU macOS slows to 41% of its speed; the host adds
  16 ms to the p99 even for a real-time program.
- While something compiles (hundreds of new processes per second) the daemon needs 1.2% of one CPU on
  this machine, a little over the 1% target.
- Without root, priorities can only be lowered and not raised back.
- The foreground app is found through X11. Under Wayland, mark it in the GUI (right-click a process).
- A system service keeps its own cgroup; there a nice value ranks it only among its own processes.

## Project documents

[SPEC](docs/SPEC.md) (requirements) · [ARCHITECTURE](docs/ARCHITECTURE.md) · [PLAN](docs/PLAN.md) ·
[BENCHMARKING](docs/BENCHMARKING.md) · [PROGRESS](docs/PROGRESS.md) (log, problems and solutions) ·
[REPORT_DATA](docs/REPORT_DATA.md) · [OS_CONCEPTS](docs/OS_CONCEPTS.md) · [DEMO_SCRIPT](docs/DEMO_SCRIPT.md) ·
[WEB_API](docs/WEB_API.md) (the web page and its bridge)

## Authors

**Mohammad Nabil Ferdous** (NSU ID 2423275042): CSE323 Operating Systems, solo project.
