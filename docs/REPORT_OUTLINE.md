# Report outline (3 to 4 pages)

Target: ~1800 to 2200 words, 3 figures, 2 tables. Two-column IEEE template or the professor's format.

1. **Title, authors, abstract** (120 words): problem, approach, headline number.
2. **Introduction** (~0.3 page): why interactive latency under load matters; default EEVDF/CFS
   treats tasks equally by weight; manual tuning is impractical. Contributions in 3 bullets.
3. **Background** (~0.4 page): CPU scheduling goals (Ch5: response time vs throughput), nice and
   weights, SCHED_BATCH/SCHED_IDLE, affinity and multicore load balancing, cgroup v2 cpu controller,
   burst prediction by exponential averaging. 1 sentence on related tools (ananicy, System76
   scheduler, sched_ext) and how ours differs (automatic classification from burst prediction,
   measured A/B, restore guarantees).
4. **Design** (~0.8 page): architecture figure; sampler (procfs = PCB data, Ch3); classifier
   (features, EMA, thresholds, hysteresis); policy table; threads and the bounded buffer
   (Ch4, Ch6); safety and privilege model.
5. **Implementation** (~0.4 page): syscall table (syscall, purpose, file); interesting details:
   parsing `stat` with `)` in names, `sched_setattr` via `syscall()`, async-signal-safe shutdown,
   diff-based apply.
6. **Evaluation** (~1 page): setup table (machine, kernel, scenarios); latency CDF figure; results
   table (p50/p95/p99/max, throughput, overhead); ablation figure; second scenario (compile) to
   show it generalises; reaction time.
7. **Challenges and solutions** (~0.5 page): from PROGRESS.md. Likely ones: noisy measurements
   (fix: alternating runs, governor, medians); class flapping (fix: hysteresis); processes exiting
   mid-read (ESRCH handling); restoring nice without CAP_SYS_NICE (privilege model); cgroup
   controller delegation; Wayland foreground detection.
8. **OS problems solved and limitations** (~0.3 page): what improved, what did not, when it helps
   least (idle machine, single core), future work (sched_ext, memory/IO co-tuning).
9. **Conclusion** (~0.1 page) and **References** (Silberschatz 10th ed; Linux man pages
   sched(7), sched_setattr(2), setpriority(2), sched_setaffinity(2), proc(5); kernel docs on
   cgroup v2, EEVDF and sched_ext).
