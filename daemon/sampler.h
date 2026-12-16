/*
 * daemon/sampler.h: reads every process from /proc once per period and builds a snapshot (SPEC F1).
 *
 * Ch3 (processes): /proc shows the scheduling part of every process's PCB as text files. Reading
 * them for every process on every tick would cost more than the 2 ms per 200 ms tick we allow, so
 * the sampler first asks each process's CPU-time clock how long the process has run (one system
 * call) and opens the files only for processes that are new, that used at least 1% of a CPU since
 * their last full reading, or that have not been read for 10 seconds. A process that has been busy
 * or asleep for 10 ticks will mostly go on like that, so from then on every second tick is enough.
 * The sampler does not even list /proc on every tick: the kernel tells which PID it handed out
 * last, and that shows what is new.
 *
 * Ch4 (threads): the kernel schedules threads, and the per-process files schedstat and status cover
 * only the main thread, so the counters of a multithreaded process are summed over all its threads.
 */
#ifndef HR_SAMPLER_H
#define HR_SAMPLER_H

#include "procread.h"

typedef struct sampler sampler_t;

/*
 * Creates a sampler that will be called every period_ms. root is "/proc", and cpu_time is NULL for
 * the real CPU-time clocks; tests pass a directory of their own and a clock that they control.
 * Returns NULL (logged) if root cannot be read or there is no memory.
 */
sampler_t *sampler_new(const char *root, int period_ms, cpu_time_fn cpu_time);

/* From now on it will be called every period_ms. */
void sampler_set_period(sampler_t *s, int period_ms);

/*
 * Read the load of the CPUs and the CPU pressure only on every n-th tick, 0: never. Nobody but the
 * user needs them, and /proc/stat is expensive. At first it is on every tick.
 */
void sampler_load_every(sampler_t *s, unsigned long n);

/*
 * Takes one snapshot. *snap must be zeroed before its first use; its memory is reused by the next
 * call with the same snapshot. A process that exits while it is being read is left out. Returns 0,
 * or -1 (logged) if there is no usable snapshot.
 */
int sampler_sample(sampler_t *s, snapshot_t *snap);

void sampler_free(sampler_t *s);
void snapshot_free(snapshot_t *snap);

/*
 * Sleeps until *deadline + period_ms and moves *deadline there. Start with the current
 * CLOCK_MONOTONIC time. Sleeping until a point in time, not for a length of time, keeps the period
 * exact however long the work in between took; after an overrun the schedule starts afresh instead
 * of trying to catch up. Returns 0, or EINTR if a signal arrived.
 */
int sampler_wait(struct timespec *deadline, int period_ms);

#endif /* HR_SAMPLER_H */
