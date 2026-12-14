/*
 * include/sp_types.h: SchedPilot's core data types (docs/ARCHITECTURE.md section 3).
 *
 * Ch3 (processes): proc_sample_t is one reading of the scheduling part of a process's PCB, as the
 * kernel exposes it in /proc/[pid]/stat, schedstat and status.
 * Ch5 (CPU scheduling): proc_state_t keeps what the classifier needs between samples, such as
 * the exponential average of CPU bursts used for SJF-style prediction.
 */
#ifndef SP_TYPES_H
#define SP_TYPES_H

#include <sched.h> /* cpu_set_t (glibc exposes it with _GNU_SOURCE, set by the Makefile) */
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h> /* pid_t */

/* Task flag for kernel threads (PF_KTHREAD in the kernel's include/linux/sched.h). */
#define SP_PF_KTHREAD 0x00200000UL

/* Workload classes (SPEC F2). FOREGROUND is a flag (proc_state_t.is_fg), not a class. */
typedef enum {
    SP_CLASS_UNKNOWN,
    SP_CLASS_INTERACTIVE,
    SP_CLASS_BATCH,
    SP_CLASS_IO_BOUND,
    SP_CLASS_IDLE
} sp_class_t;

/* One raw reading of one process, like a slice of its PCB (Ch3). */
typedef struct {
    pid_t pid, ppid;
    unsigned long long starttime;               /* clock ticks after boot; (pid, starttime) = id */
    char comm[16];                              /* copied with a limit: kthread names can be longer */
    char state;                                 /* R S D Z T ... (main thread) */
    unsigned long flags;                        /* SP_PF_KTHREAD marks a kernel thread */
    int num_threads;                            /* field 20 of stat */
    unsigned long long utime, stime;            /* clock ticks, all threads */
    unsigned long long run_ns, wait_ns, slices; /* schedstat, summed over threads */
    unsigned long long vol_cs, nonvol_cs;       /* status, summed over threads */
    int nice, policy, processor;                /* main thread */
    bool detailed;                              /* schedstat/status were read this tick */
} proc_sample_t;

/* Saved originals of one thread the daemon changed; restored on exit or when switched off. */
typedef struct {
    pid_t tid;
    int nice, policy;
    cpu_set_t affinity;
} thread_orig_t;

/* What the daemon remembers about one process between samples. */
typedef struct {
    proc_sample_t last; /* last detailed reading ... */
    double last_t;      /* ... and when it was taken (CLOCK_MONOTONIC, seconds) */
    double tau_burst_ms; /* Ch5: exponential average of the CPU burst */
    double cpu_share, run_share, vol_ratio, d_state_share;
    unsigned d_hist;             /* last 10 samples, 1 bit each: was it in state D? */
    unsigned idle_ticks;         /* consecutive samples below the IDLE threshold */
    sp_class_t cls, pending_cls; /* hysteresis: committed class and candidate */
    int pending_count;           /* equal candidate readings so far (class changes only) */
    bool is_fg, touched, spawner;
    double credit_t[8]; /* ring of recent spawner credit times (CLOCK_MONOTONIC, s) */
    int n_credits;
    struct {
        char *cgroup; /* original cgroup path (heap) */
        thread_orig_t *threads;
        size_t n_threads;
    } original;
    struct {
        int nice, policy;
        bool affinity_limited;
        const char *group;
    } applied;
} proc_state_t;

#endif /* SP_TYPES_H */
