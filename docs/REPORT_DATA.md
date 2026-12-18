# Numbers and figures for the report

Every number below comes from `bench/results/final/`: `summary.json` (the medians of all runs) and
`tables.md` (the same with the smallest and the largest run). `bench/plot.py bench/results/final` draws
the figures again from the raw frames. Numbers are medians of 15 runs; "a to b" is the range from the
smallest to the largest run.

## 1. Setup (for the "Evaluation" section)

| | |
|---|---|
| Machine | Virtual machine: 4 vCPUs, 2.8 GiB RAM, Ubuntu 24.04.5 LTS, kernel 7.0.0-44-generic (EEVDF, `PREEMPT_DYNAMIC`, preemption full/lazy, HZ 1000) |
| Host | MacBook Pro 12,1: Intel i5-5257U, 2 cores / 4 threads, 8 GB; macOS 12.7.6; UTM (QEMU with Apple's Hypervisor framework). macOS limits the CPU to 41% of its speed (failed battery). The screen was off and nobody used the Mac during the runs (`host.log`). |
| Interactive program | `latprobe`: wakes up every 5 ms with `clock_nanosleep(TIMER_ABSTIME)`, then computes for 0.5 ms (one "frame"). It measures how late each wake-up is (lateness) and how long it waited in the run queue (`/proc/self/schedstat`). |
| Background load | `loaded`: 8 CPU-bound workers (2 per CPU). `loaded-spare`: 6 workers on 3 CPUs, 1 CPU left to the host. `compile`: `make -j4` of this project, again and again. `mixed`: 8 workers, half of them write and read files. `idle`: no load. |
| Modes | `default`: Linux as it is. `optimized`: Headroom. `floor`: no Headroom, but the probe runs at real-time priority (SCHED_FIFO), so no other process can delay it: the best any scheduler could do on this machine. |
| Method | 15 runs of 20 s for each mode and scenario (5 s of warm-up are not counted), 4000 frames per run. Modes alternate in every round, so slow changes of the host hit all modes alike. Rounds 1 to 5 ran on 17 Dec from 00:20, rounds 6 to 15 from 20:06 (after a restart; same code, commits 410f615 and 105fd02 differ only in `run_bench.py`). |

## 2. Headline: `loaded` (2 CPU-bound jobs per CPU)

| | Linux default | Headroom | Best possible (`floor`) | Change |
|---|---|---|---|---|
| Lateness p50 | 4.2 ms | 3.2 ms | 3.3 ms | -22% |
| Lateness p95 | 17.5 ms | 10.2 ms | 9.7 ms | -42% |
| **Lateness p99** | **28.7 ms** (23.9 to 169.2) | **18.1 ms** (14.5 to 69.0) | 16.1 ms | **-37%** |
| Run-queue wait p95 | 8.36 ms | 0.24 ms | 0.03 ms | -97% |
| Run-queue wait p99 | 12.11 ms | 4.86 ms | 0.17 ms | -60% |
| Missed frames (more than 5 ms late) | 43.0% | 32.7% | 32.4% | -10.3 points |
| Background throughput | 3381 units/s | 3343 units/s | 3406 units/s | **-1.1%** |
| Daemon CPU time | | 0.57% of one CPU (0.46 to 0.82) | | |

Sentence for the abstract: *Under a background load of two CPU-bound jobs per CPU, Headroom cut the p99
lateness of an interactive program from 28.7 ms to 18.1 ms (-37%) and its p99 wait in the run queue from
12.1 ms to 4.9 ms (-60%), while the background work lost 1.1% of its throughput; the daemon itself used
0.57% of one CPU.*

## 3. The targets of docs/SPEC.md

| Target | Result | Met? |
|---|---|---|
| p99 lateness at least 50% lower | -37% (28.7 to 18.1 ms) | **no** (see below) |
| Throughput at most 10% lower | -1.1% | yes |
| Daemon overhead under 1% of one CPU (200 ms period) | 0.57% (`loaded`), 0.42% (`idle`), 0.41% (`loaded-spare`), 0.91% (`mixed`), 1.20% (`compile`) | yes, except while compiling |
| Reaction time under 2 s | median 0.16 s, at most 0.41 s (20 times) | yes |

**Why the 50% was missed, and what Headroom reached instead.** Even the probe at real-time priority,
which no process can delay, has a p99 lateness of 16.1 ms. That part does not come from the Linux
scheduler: macOS takes the CPU away from the virtual machine for moments, and the timers of the VM fire
late. So in this setup a scheduler can at best go from 28.7 to 16.1 ms, which is -44%. Headroom removes
(28.7 - 18.1) / (28.7 - 16.1) = **85% of the delay that a scheduler can remove** (computed from the
unrounded medians in `summary.json`: 28.68, 18.07, 16.14 ms). In the run-queue wait, the part that the
Linux scheduler decides alone, the p95 drops by 97%. When the host keeps one CPU for itself
(`loaded-spare`), Headroom reaches the floor: 8.6 ms against 8.7 ms. On real hardware the floor would be
much lower, but that was not measured.

**Why compiling costs more than 1%.** `make` starts hundreds of short processes every second, and each
new process is read from `/proc` and classified. On this slowed-down CPU that costs 1.20% of one CPU.

## 4. Which part helps? (ablation, `loaded`; figure `parts.png`)

Each mode adds one setting to the one above it.

| Mode | Lateness p99 | Run-queue wait p99 | Throughput (% of default) |
|---|---|---|---|
| Linux default | 28.7 ms | 12.11 ms | 100% |
| nice (+10 for the batch jobs, -5 for the foreground app) | 17.8 ms | 6.74 ms | 100.4% |
| + SCHED_BATCH for the batch jobs | 17.4 ms | 6.82 ms | 99.7% |
| + cgroup `cpu.weight` 10 for the batch jobs (= Headroom) | 18.1 ms | 4.86 ms | 98.9% |
| + reserved CPU for the foreground app (`--reserve-core`) | 13.9 ms | 0.51 ms | 75.2% |

- The nice values bring most of the gain. The three middle rows differ by less than the runs vary (their
  ranges overlap), so for the p99 lateness they are equal. The cgroup weight still lowers the p99 wait in
  the run queue (6.7 to 4.9 ms).
- A reserved CPU is the only thing that goes below the floor, because the probe then has a CPU of its own
  and does not even share it with a real-time-scheduled neighbour. But it costs a quarter of the
  background work (1 of 4 CPUs), which breaks the 10% target. That is why it is off by default.

## 5. Other kinds of load (figure `scenarios.png`)

| Scenario | p99 lateness default | Headroom | floor | Change | Throughput change | Daemon |
|---|---|---|---|---|---|---|
| `loaded` | 28.7 ms | 18.1 ms | 16.1 ms | -37% | -1.1% | 0.57% |
| `loaded-spare` | 15.1 ms | 8.6 ms | 8.7 ms | -43% | -0.4% | 0.41% |
| `compile` | 21.4 ms | 17.1 ms | 17.5 ms | -20% | -0.6% | 1.20% |
| `mixed` | 32.5 ms | 18.8 ms | 18.2 ms | -42% | -0.6% | 0.91% |
| `idle` | 3.0 ms | 3.0 ms | 3.0 ms | 0% | | 0.42% |

In every scenario with load, Headroom ends within 2 ms of the floor. On an idle machine it changes
nothing, as it should.

## 6. Reaction time

From the start of a new CPU-bound job until all its processes are demoted (20 times): median 0.16 s, at
most 0.41 s (`reaction.log`, `summary.json`). One sample takes 200 ms, and a process needs a few samples
before it counts as BATCH.

## 7. Figures

All in `bench/results/final/figures/`, 200 dpi.

| File | Suggested caption |
|---|---|
| `percentiles.png` | Lateness of the interactive probe under full load (left) and the part of it spent waiting in the run queue (right). Bars: median of 15 runs; lines: smallest to largest run. |
| `cdf.png` | Share of all frames up to a given lateness. Thick: all frames of all runs; thin: single runs. Headroom's curve lies close to the best possible one. |
| `timeline.png` | The optimizer switched off and on during one run (15 runs). Line: median p99 in windows of 0.83 s; band: the middle half of the runs. The run-queue wait drops within the first second after switching on. |
| `parts.png` | Ablation: what each setting adds, and what it costs the background work. |
| `scenarios.png` | p99 lateness under five kinds of background load. |
| `docs/img/gui.png` | The GUI during the live demo: process table with classes, and the latency graphs. |

Use `percentiles.png` (or `cdf.png`), `parts.png` and `timeline.png` if there is room for three.

## 8. Challenges and solutions (details in docs/PROGRESS.md)

1. **The Mac disturbs every measurement.** A browser, the Mac's screen or a macOS maintenance job each
   made the probe up to seconds late. Solution: many short runs (15 x 20 s) with alternating modes,
   medians, a `floor` mode that shows how much latency the machine adds anyway, and a log of the Mac
   (`host.log`) that decides which rounds count, never the results.
2. **A benchmark can be interrupted** (the Mac was put to sleep during the first attempt). Solution:
   `run_bench.py --resume` goes on after the last complete round and checks that the machine is still
   the same.
3. **Undoing every change, even after a crash.** The original nice, policy, affinity and cgroup of each
   thread are written to a state file before the first change; `headroomd --restore` undoes them after
   `kill -9`. A safety audit found four ways in which changes could stay behind (SIGPIPE, SIGQUIT, a
   program whose main thread had ended, children that had inherited a change); all are fixed and tested.
4. **Processes come and go all the time.** Any `/proc` read or system call can fail with `ESRCH`; the
   daemon then skips that process. A process is identified by its PID and its start time, so a reused
   PID is never mistaken for the old process.
5. **Classes must not flap.** Exponential average of the CPU bursts plus hysteresis: a class changes only
   after several samples agree.
6. **The daemon's own cost.** With the JSON output for the GUI it first needed more than the 1% target.
   Processes that have slept for a while are read less often, and only one line per second lists all of
   them; in the final runs it needed 0.57%.
7. **A GUI that hangs must not stop the daemon.** The daemon checks how much is unread in the pipe and
   skips a line rather than block. When the GUI ends, the end of the pipe counts as "quit".
8. **The GUI itself was expensive**: redrawing the graphs and the table took most of a CPU. Fewer
   redraws, axes that change only in steps, and a table that is updated once a second fixed it.

## 9. Limits (for the "Limitations" section)

- Measured only in a virtual machine on a slowed-down laptop; the floor of 16 ms comes from the host.
- In user mode (without root) Headroom can only lower priorities, and cannot raise them back.
- The foreground app is found through X11; under Wayland the user marks it in the GUI.
- While something compiles, the daemon needs a little more than 1% of one CPU on this machine.
- A system service keeps its cgroup; its nice value then ranks it only among its own processes.
