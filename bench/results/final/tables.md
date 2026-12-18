# Results of final

15 runs per mode, 20 s each. Every number is the median of the runs, with the smallest and the largest run in brackets.

Commit 410f615, kernel 7.0.0-44-generic, 4 CPUs (Intel Core Processor (Broadwell)), qemu, host: MacBookPro12,1 (i5-5257U, 2 cores / 4 threads, 8 GB), macOS 12.7.6, UTM (QEMU/hvf), CPU_Speed_Limit 41%, screen off.

## loaded: 2 CPU-bound jobs per CPU

p99 lateness went from 28.7 ms to 18.1 ms (-37%), while the background throughput changed by -1.1%.

| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames | Throughput | Daemon |
|---|---|---|---|---|---|---|---|---|
| default | 4.2 (3.9 to 4.6) ms | 17.5 (15.9 to 45.7) ms | 28.7 (23.9 to 169.2) ms | 8.36 (7.82 to 9.65) ms | 12.11 (11.18 to 13.86) ms | 43.0 (39.8 to 46.5)% | 3381 (2665 to 3456) units/s |  |
| optimized | 3.2 (3.0 to 3.7) ms | 10.2 (9.4 to 15.9) ms | 18.1 (14.5 to 69.0) ms | 0.24 (0.21 to 0.37) ms | 4.86 (2.81 to 6.61) ms | 32.7 (31.2 to 36.9)% | 3343 (3043 to 3414) units/s | 0.57 (0.46 to 0.82)% of a CPU |
| floor | 3.3 (2.6 to 3.6) ms | 9.7 (9.2 to 19.1) ms | 16.1 (14.7 to 95.3) ms | 0.03 (0.01 to 0.04) ms | 0.17 (0.14 to 0.20) ms | 32.4 (26.1 to 36.4)% | 3406 (2973 to 3484) units/s |  |
| nice-only | 3.3 (2.4 to 3.6) ms | 10.4 (9.7 to 12.7) ms | 17.8 (15.2 to 91.7) ms | 0.25 (0.23 to 1.67) ms | 6.74 (4.55 to 9.88) ms | 33.6 (23.1 to 35.6)% | 3393 (2581 to 3472) units/s | 0.60 (0.44 to 0.85)% of a CPU |
| nice-batch | 3.3 (2.8 to 3.5) ms | 10.2 (9.7 to 16.6) ms | 17.4 (16.3 to 42.6) ms | 0.26 (0.23 to 0.66) ms | 6.82 (5.08 to 10.01) ms | 33.9 (30.6 to 34.8)% | 3370 (2296 to 3448) units/s | 0.56 (0.43 to 1.05)% of a CPU |
| reserve-core | 1.5 (1.4 to 2.2) ms | 8.0 (7.0 to 9.9) ms | 13.9 (10.3 to 21.7) ms | 0.08 (0.01 to 0.11) ms | 0.51 (0.41 to 0.64) ms | 10.7 (7.8 to 17.8)% | 2543 (2050 to 2582) units/s | 0.53 (0.47 to 0.67)% of a CPU |

## loaded-spare: the same, 1 CPU left to the host

p99 lateness went from 15.1 ms to 8.6 ms (-43%), while the background throughput changed by -0.4%.

| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames | Throughput | Daemon |
|---|---|---|---|---|---|---|---|---|
| default | 1.6 (1.4 to 6.5) ms | 7.5 (6.6 to 127.0) ms | 15.1 (13.6 to 242.9) ms | 3.88 (3.80 to 9.42) ms | 8.54 (7.03 to 30.40) ms | 12.3 (11.2 to 55.9)% | 2572 (1474 to 2589) units/s |  |
| optimized | 1.1 (1.0 to 2.4) ms | 4.8 (3.8 to 73.6) ms | 8.6 (7.8 to 137.7) ms | 0.19 (0.17 to 0.40) ms | 0.39 (0.29 to 2.36) ms | 4.7 (3.5 to 33.6)% | 2561 (1357 to 2587) units/s | 0.41 (0.38 to 1.68)% of a CPU |
| floor | 1.0 (1.0 to 1.3) ms | 4.4 (3.6 to 7.2) ms | 8.7 (7.3 to 28.7) ms | 0.01 (0.00 to 0.02) ms | 0.10 (0.06 to 0.18) ms | 4.1 (3.2 to 7.8)% | 2545 (2205 to 2583) units/s |  |

## compile: make -j (compiling)

p99 lateness went from 21.4 ms to 17.1 ms (-20%), while the background throughput changed by -0.6%.

| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames | Throughput | Daemon |
|---|---|---|---|---|---|---|---|---|
| default | 2.7 (2.5 to 3.3) ms | 12.4 (11.3 to 60.5) ms | 21.4 (18.4 to 424.6) ms | 2.34 (1.82 to 4.87) ms | 10.27 (10.00 to 12.13) ms | 31.6 (29.9 to 37.5)% | 4 (3 to 4) files/s |  |
| optimized | 2.5 (1.9 to 2.8) ms | 10.4 (9.4 to 13.7) ms | 17.1 (16.2 to 99.3) ms | 0.39 (0.32 to 0.85) ms | 6.54 (3.41 to 9.43) ms | 28.9 (18.4 to 31.1)% | 4 (3 to 4) files/s | 1.20 (1.08 to 1.97)% of a CPU |
| floor | 2.4 (2.0 to 2.8) ms | 10.1 (9.6 to 14.9) ms | 17.5 (15.5 to 37.5) ms | 0.09 (0.07 to 0.15) ms | 0.36 (0.27 to 2.29) ms | 28.6 (21.6 to 32.7)% | 4 (2 to 4) files/s |  |

## mixed: CPU-bound and file I/O jobs

p99 lateness went from 32.5 ms to 18.8 ms (-42%), while the background throughput changed by -0.6%.

| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames | Throughput | Daemon |
|---|---|---|---|---|---|---|---|---|
| default | 4.3 (3.9 to 4.9) ms | 18.0 (15.7 to 35.9) ms | 32.5 (25.1 to 112.2) ms | 6.65 (5.69 to 8.38) ms | 12.92 (11.90 to 16.91) ms | 44.5 (40.4 to 49.0)% | 2576 (2421 to 2685) units/s |  |
| optimized | 3.7 (2.7 to 4.0) ms | 11.4 (10.3 to 19.1) ms | 18.8 (17.1 to 61.6) ms | 0.72 (0.59 to 1.00) ms | 8.95 (5.37 to 10.38) ms | 38.4 (29.9 to 42.6)% | 2562 (2295 to 2620) units/s | 0.91 (0.77 to 1.14)% of a CPU |
| floor | 3.6 (1.8 to 4.4) ms | 10.5 (8.2 to 17.0) ms | 18.2 (11.9 to 62.5) ms | 0.06 (0.05 to 4.13) ms | 0.42 (0.27 to 12.42) ms | 37.1 (16.1 to 45.1)% | 2643 (1997 to 2783) units/s |  |

## idle: no other work

p99 lateness went from 3.0 ms to 3.0 ms (-0%).

| Mode | Lateness p50 | p95 | p99 | Run-queue wait p95 | p99 | Late frames | Throughput | Daemon |
|---|---|---|---|---|---|---|---|---|
| default | 1.7 (1.6 to 1.8) ms | 2.8 (2.5 to 5.2) ms | 3.0 (3.0 to 34.2) ms | 0.00 (0.00 to 0.00) ms | 0.18 (0.14 to 0.23) ms | 0.0 (0.0 to 5.1)% |  |  |
| optimized | 1.7 (1.7 to 1.8) ms | 2.7 (2.6 to 6.7) ms | 3.0 (2.9 to 49.7) ms | 0.00 (0.00 to 0.02) ms | 0.18 (0.17 to 0.24) ms | 0.0 (0.0 to 5.7)% |  | 0.42 (0.37 to 0.95)% of a CPU |
| floor | 1.7 (1.6 to 1.8) ms | 2.7 (2.5 to 2.9) ms | 3.0 (2.9 to 28.5) ms | 0.00 (0.00 to 0.00) ms | 0.11 (0.09 to 0.14) ms | 0.0 (0.0 to 2.2)% |  |  |

## Reaction time

From the start of a new load until all its processes are demoted: median 0.16 s, at most 0.41 s (20 times).
