---
description: Run an A/B benchmark scenario and summarise it
argument-hint: <scenario, e.g. loaded>
---
Follow docs/BENCHMARKING.md. Run scenario `$ARGUMENTS` with modes default and optimized, 5 runs each,
alternating, via `python3 bench/run_bench.py --scenario $ARGUMENTS --runs 5 --duration 60`
(if sudo is needed, print the command for me to run instead). Then run bench/plot.py on the result
folder, and report p50/p95/p99/max latency, throughput and overhead for each mode as a table, with
the % change, and say whether the SPEC targets were met. Never edit result files by hand.
