<!-- Claude Code: fill every <...> with real values from bench/results/final. Delete this comment. -->
# SchedPilot: keep your foreground app smooth under heavy load

> A workload-aware CPU scheduling optimizer for Linux. It watches every process, learns which ones
> are interactive and which are heavy background jobs, and retunes the kernel scheduler live with
> real syscalls. **Result: p99 input latency down <Z>% under full CPU load, at <W>% throughput cost.**

![Demo](docs/img/demo.gif)

## The headline result
| Under 2x CPU background load | Default Linux (EEVDF) | SchedPilot | Change |
|---|---|---|---|
| p99 interactive latency | <X> ms | <Y> ms | **-<Z>%** |
| Missed frames (> 5 ms late) | <a>% | <b>% | <..> |
| Background throughput | <t1> units/s | <t2> units/s | -<W>% |
| Daemon overhead | | <o>% of one core | |

![Latency CDF](docs/img/latency_cdf.png)

## The problem
Linux's fair scheduler does not know which app you are looking at. A background compile and your video
call get the same treatment, so the call stutters. Fixing it by hand with `nice`/`chrt`/`taskset`
is tedious and goes stale as workloads change.

## How it works
1. **Observe**: samples `/proc/[pid]/stat`, `schedstat`, `status` every 200 ms (PCB-level data).
2. **Predict**: estimates each task's next CPU burst with exponential averaging
   (`tau(n+1) = a*t(n) + (1-a)*tau(n)`, the SJF predictor) plus context-switch patterns.
3. **Classify**: INTERACTIVE / BATCH / IO_BOUND / IDLE, with hysteresis so classes do not flap.
4. **Act**: `setpriority`, `sched_setattr` (SCHED_BATCH), cgroup v2 `cpu.weight`, and optionally
   `sched_setaffinity` (keeps a core free for the foreground app).
5. **Restore**: every change is undone on exit or signal.

<architecture diagram image>

## OS concepts and syscalls used
<table from docs/OS_CONCEPTS.md: concept, chapter, where in code>

## Quick start
```bash
git clone <repo> && cd schedpilot
./scripts/check_env.sh && ./scripts/install_deps.sh
make && make test
sudo ./build/schedpilotd --dry-run --verbose   # see what it would do
python3 -m schedpilot_gui                       # GUI, press "Run live demo"
```

## Reproduce the benchmark
```bash
python3 bench/run_bench.py --scenario loaded --runs 5 --duration 60
python3 bench/plot.py bench/results/<run-id>
```

## What makes it interesting
<3 bullets: e.g. diff-based apply keeps overhead under X%; ablation shows which knob matters most;
(stretch) the same policy as a real kernel scheduler with sched_ext>

## Ablation: which knob matters?
<bar chart + 2 sentences>

## Limitations
<honest list: Wayland foreground detection, user mode cannot restore lowered nice, gains small on idle machines...>

## Authors
<names, CSE323, university, semester>
