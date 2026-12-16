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
- Close browsers and other heavy apps. Same machine, same power source (laptop on AC) for every run.
- Turn off our daemon between runs; check nothing from a previous run is still alive.

## Scenarios (`bench/scenarios.yaml`)
| Name | Background load | Interactive probe |
|---|---|---|
| idle | none | latprobe 5 ms period, 0.5 ms work |
| loaded | stressgen cpu, workers = 2 x nCPU | same |
| mixed | stressgen mixed (CPU + file I/O) | same |
| compile | `make -j$(nproc)` of a fixed project version (e.g. a pinned tag of a mid-size C project) | same |
| real-app (demo only) | stressgen cpu | a real app, e.g. scrolling in Firefox, or `glxgears` FPS |

## Modes
`default` (daemon off), `optimized` (daemon on: nice + SCHED_BATCH + cgroup weight, core
reservation off), ablations (`nice-only`, `+batch`, `+cgroup`, `+reserve-core`), and `scx` (stretch).

## Procedure per run
1. Start background load. 2. Start latprobe. 3. Start daemon (if mode needs it).
4. Warm-up 5 s (discarded). 5. Measure 60 s. 6. Stop all, `waitpid` everything, cool-down 5 s.
Alternate modes (A B A B ...), at least 5 runs per mode per scenario.

## Metrics
- **Latency**: wake-up lateness of latprobe in microseconds: p50, p95, p99, p99.9, max; plus share
  of "missed frames" (lateness > 1 period).
- **Throughput**: stressgen work units per second (sum over workers), or compile wall time.
- **Overhead**: daemon CPU % (`getrusage`), syscalls per second (count in daemon).
- **Reaction time**: time from stressgen start to all workers classified BATCH.

## Reporting
- Report median of runs and min-max or 95% CI as error bars. Never cherry-pick the best run.
- Headline sentence format: "Under a 2xCPU background load, Headroom cut p99 interactive latency
  from X ms to Y ms (Z% lower) while background throughput fell by W%."
- Keep every raw CSV. Figures are generated only by `bench/plot.py` from those CSVs.
