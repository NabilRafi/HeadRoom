# Headroom: Benchmarking Method

The grade depends on a convincing, honest before/after. Follow this exactly.

## Machine setup (record all of it in `bench/results/<run>/env.json`)
- Kernel (`uname -r`), CPU model, core/thread count, RAM, VM or bare metal, desktop session (X11/Wayland).
- Architecture (`uname -m`) and virtualization (`systemd-detect-virt`); for a VM also the host
  (e.g. "MacBook Air M2, UTM, 4 vCPU, 8 GB").
- CPU governor set to `performance` if available (`cpupower frequency-set -g performance`); note if not.
  Inside a VM there is usually no governor: skip it and say so.
- On a Mac host: plugged in, heavy host apps closed, no sleep, same VM settings for every run.
  In the report, state that numbers come from a VM and compare only runs from the same VM.
- **Clock**: `scripts/check_env.sh` must report a fast clock source (`tsc`, `tsc-early`, `kvm-clock`
  or `arch_sys_counter`). In UTM on an Intel Mac the kernel cannot calibrate the TSC and falls back to
  `acpi_pm`, where one `clock_gettime` takes 32 us instead of 0.06 us. Fix inside the VM: create
  `/etc/default/grub.d/50-headroom-clock.cfg` with the line
  `GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT tsc_early_khz=2700000 tsc=reliable"`, run
  `sudo update-grub` and restart. The number is the frequency of the host's TSC in kHz; on the Mac,
  `sysctl machdep.tsc.frequency` shows it in Hz.
- **Host CPU speed**: macOS can cap the speed of the CPU. `pmset -g therm` shows the current
  `CPU_Speed_Limit`; record it before and after every set of runs, and do not compare runs made
  under different limits.
- **Nobody uses the Mac, and its screen is off.** Drawing a single window that keeps changing raised the
  p99 lateness of the probe at real-time priority from 16 to about 100 ms (trial runs), because macOS then
  takes the CPU away from the virtual machine. `scripts/host_log.py` logs what else the Mac does during
  the runs.
- Services that start by themselves in the meantime would be measured too:
  `sudo systemctl stop apt-daily.timer fwupd-refresh.timer plocate-updatedb.timer sysstat-collect.timer`,
  and `start` afterwards. `systemctl list-timers` shows which ones are due.
- Close browsers and other heavy apps. Same machine, same power source (laptop on AC) for every run.
- Turn off our daemon between runs; check nothing from a previous run is still alive.

## Scenarios (`bench/scenarios.yaml`)
| Name | Background load | Interactive probe |
|---|---|---|
| idle | none | latprobe 5 ms period, 0.5 ms work |
| loaded (headline) | stressgen cpu, workers = 2 x nCPU | same |
| loaded-spare | as loaded, but probe and load use all CPUs except one, with 2 workers per CPU used | same |
| mixed | stressgen mixed (CPU + file I/O) | same |
| compile | `make -j$(nproc)` of this project itself, again and again (its version is in `env.json`) | same |
| real-app (demo only) | stressgen cpu | a real app, e.g. scrolling in Firefox, or `glxgears` FPS |

`compile` is the second load, used to check that nothing was tuned for `stressgen` only. Compiling this
project needs no download, and the code is the same in every run.

`loaded-spare` is there because of the virtual machine. When all its CPUs are busy, macOS takes 10 to
13% of their time away in pieces of many milliseconds, and no Linux scheduler can do anything about
that. With one CPU left to the host, the measurement shows more of the scheduler and less of the host.
It is always reported next to `loaded`, never instead of it.

## Modes
`default` (daemon off), `optimized` (daemon on, with its normal settings) and `scx` (stretch).
The ablations show which part helps. Each one adds a part to the one before:

| Mode | nice | SCHED_BATCH | Cgroup for batch jobs | Reserved core |
|---|---|---|---|---|
| `nice-only` | x | | | |
| `nice-batch` | x | x | | |
| `optimized` | x | x | x | |
| `reserve-core` | x | x | x | x |

In all of them the probe is the foreground app (`--fg`) and gets the boost.

`switching` is for the timeline only: the daemon runs all the time, and the optimizer is switched off, on,
off and on again during one run. The figure shows the p99 in short windows, as the median of all runs with
the middle half of them around it: in a window that short one pause of the host is enough to move the p99
of a single run far away.

`floor` is a reference, not a way to tune a system: the daemon is off and the probe itself runs at
real-time priority (SCHED_FIFO), so it never waits for a normal process. No scheduler can do better.
The latency left in this mode comes from the machine: late timers and time taken by the host.

## Procedure per run
1. Start background load. 2. Start latprobe. 3. Start daemon (if mode needs it).
4. Warm-up 5 s (discarded). 5. Measure. 6. Stop all, `waitpid` everything, cool-down.
Alternate modes (A B A B ...), at least 5 runs per mode per scenario.

`bench/scenarios.yaml` lists the sets of measurements. `run_bench.py --plan final` makes all numbers for
the README and the report: **15 runs of 20 s** per mode. The first plan was 5 runs of 60 s. That is the
same time in total, but trial runs showed that now and then something on the Mac needs the CPU for a few
seconds. This spoils the p99 of the whole run, however long it is. With many short runs it spoils only a
few of them, for all modes alike, and the median leaves them out.

One round measures every scenario and mode once. If the benchmark is interrupted, `--resume` goes on after
the last whole round; an unfinished round is measured again from its start. A round during which somebody
used the Mac is also measured again. That is decided from `host.log`, never from the results.

Probe and load must run in the same login session and the same CPU cgroup. `nice` only ranks
processes of one cgroup; between two cgroups the CPU is divided by `cpu.weight` first. `run_bench.py`
starts both itself, which takes care of that, and records the cgroup in `env.json`.

## Metrics
- **Latency** (headline: p99): wake-up lateness of latprobe in microseconds: p50, p95, p99, p99.9,
  max; plus share of "missed frames" (lateness > 1 period). Every planned frame counts, also those
  that were due while an earlier one was late; leaving them out would hide the long delays.
- **Run-queue wait** per frame: the part of the lateness that the scheduler decides, counted by the
  kernel (`schedstat`). Timer delays and time taken by the host are not in it.
- **Throughput**: stressgen work units per second (sum over workers), or compile wall time.
- **Overhead**: CPU time of all threads of the daemon during the measured time (`schedstat`), and the
  number of system calls that changed a priority (counted by the daemon).
- **Reaction time**: the daemon is running, then stressgen starts. How long does it take until every
  worker has its new nice value (checked every 5 ms)? Measured 20 times.

## Reporting
- Report median of runs and min-max or 95% CI as error bars. Never cherry-pick the best run.
- Headline sentence format: "Under a 2xCPU background load, Headroom cut p99 interactive latency
  from X ms to Y ms (Z% lower) while background throughput fell by W%."
- `run_bench.py` warns if the background load was not equally fast in all runs of a mode: then something
  else has used the CPUs. Check `host.log` for what it was.
- Keep every raw CSV. `bench/plot.py` generates everything else from them, inside the folder of the run:
  `tables.md` and `figures/` with `percentiles.png`, `cdf.png`, `parts.png` (the ablations),
  `scenarios.png` and `timeline.png`.
