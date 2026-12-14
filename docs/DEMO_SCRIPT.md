# Demo video script (2 to 3 minutes)

Record with OBS at 1080p, X11 session, mic on. Practise twice. Show the GUI full screen most of the time.

| Time | Show | Say (roughly) |
|---|---|---|
| 0:00-0:15 | Title card: name, one-line pitch, your names | "SchedPilot makes Linux keep your foreground app smooth even when the CPU is maxed out." |
| 0:15-0:35 | Terminal: start `stressgen` (2xCPU). Open a real app (Firefox scrolling a long page or `glxgears`), visibly stuttering | "Here the default scheduler treats this compile-like load the same as my app, so it stutters." |
| 0:35-1:05 | GUI process table: workers turn BATCH (orange), app INTERACTIVE+FG (green), predicted bursts shown | "Every 200 ms we read each process's scheduling stats from /proc, predict its next CPU burst with exponential averaging, and classify it." |
| 1:05-1:40 | Press Optimizer ON. Latency graph drops; real app smooth again. Show nice/policy/CPU columns change | "Now it calls setpriority, sched_setattr and sched_setaffinity, and sets cgroup weights. Latency drops from X to Y ms." |
| 1:40-2:10 | Benchmark tab: CDF and bar charts, ablation | "Over 5 runs each, p99 latency fell Z percent while background throughput fell only W percent. Overhead is under 1 percent." |
| 2:10-2:30 | Press OFF / quit daemon; `ps` shows priorities restored | "Every change is undone on exit." |
| 2:30-2:50 | (stretch) sched_ext mode, or README on GitHub | "The same policy also runs as a kernel scheduler with sched_ext. Code and data are on GitHub." |

Tips: on a Mac, record the VM window with Cmd+Shift+5 or OBS on macOS; `glxgears` may use software
rendering in a VM, so prefer Firefox scrolling. Increase GUI font size; pre-start the GUI; cut dead time; keep a recorded fallback take of the live demo.
