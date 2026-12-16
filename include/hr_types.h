/*
 * include/hr_types.h: Headroom's core data types (docs/ARCHITECTURE.md section 3).
 *
 * Ch3 (processes): proc_sample_t is one reading of the scheduling part of a process's PCB, as the
 * kernel exposes it in /proc/[pid]/stat, schedstat and status.
 * Ch5 (CPU scheduling): proc_state_t keeps what the classifier needs between samples, such as
 * the exponential average of CPU bursts used for SJF-style prediction.
 */
#ifndef HR_TYPES_H
#define HR_TYPES_H

#include <sched.h> /* cpu_set_t (glibc exposes it with _GNU_SOURCE, set by the Makefile) */
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h> /* pid_t */

/* Task flag for kernel threads (PF_KTHREAD in the kernel's include/linux/sched.h). */
#define HR_PF_KTHREAD 0x00200000UL

/* Workload classes (SPEC F2). FOREGROUND is a flag (proc_state_t.is_fg), not a class. */
typedef enum {
    HR_CLASS_UNKNOWN,
    HR_CLASS_INTERACTIVE,
    HR_CLASS_BATCH,
    HR_CLASS_IO_BOUND,
    HR_CLASS_IDLE
} hr_class_t;

/*
 * One raw reading of one process, like a slice of its PCB (Ch3).
 *
 * The sampler reads a process in full only when that is worth the cost (see sampler.h). In
 * between, the sample repeats the last full reading with detailed = false; only cpu_ns is new.
 */
typedef struct {
    pid_t pid, ppid;
    unsigned long long starttime;    /* clock ticks after boot; (pid, starttime) = id */
    char comm[16];                   /* copied with a limit: kthread names can be longer */
    char state;                      /* R S D Z T ... (main thread) */
    unsigned long flags;             /* HR_PF_KTHREAD marks a kernel thread */
    int num_threads;                 /* field 20 of stat */
    unsigned long long utime, stime; /* clock ticks, all threads */
    unsigned long long cpu_ns;       /* CPU-time clock of the whole process, read every tick */
    unsigned long long run_ns, wait_ns, slices; /* schedstat, summed over threads */
    unsigned long long vol_cs, nonvol_cs;       /* status, summed over threads */
    int nice, policy, processor;                /* main thread */
    double t;                                   /* time of the full reading (CLOCK_MONOTONIC, s) */
    bool detailed;                              /* read in full this tick */
} proc_sample_t;

#define HR_MAX_CPUS 256

/* How long a CPU has been busy since boot, in clock ticks (/proc/stat). */
typedef struct {
    unsigned long long busy, total;
} cpu_ticks_t;

/* One reading of the whole system: what the sampler hands to the policy thread every period. */
typedef struct {
    double t_mono, t_boot, t_wall; /* CLOCK_MONOTONIC, _BOOTTIME and _REALTIME, seconds */
    int period_ms;                 /* the planned time between two snapshots */
    cpu_ticks_t cpu_all, cpus[HR_MAX_CPUS];
    int n_cpus;           /* 0: the load was not read this time (sampler_load_every) */
    double psi_cpu_avg10; /* % of the last 10 s in which some task waited for a CPU; -1 = no PSI */
    proc_sample_t *procs; /* user processes in pid order (heap); kernel threads are left out */
    size_t n_procs, cap_procs;
    size_t n_kthreads, n_detailed;
} snapshot_t;

/* How the kernel schedules one thread (Ch5). */
typedef struct {
    int nice, policy;
    unsigned long long flags; /* SCHED_FLAG_RESET_ON_FORK: kept as it is */
    unsigned long long slice; /* time slice that the program has chosen itself, 0: the default */
    cpu_set_t cpus;           /* affinity: where it may run */
} sched_settings_t;

/* What the daemon has changed about a process (daemon/change.h). */
struct change;

/* What the daemon remembers about one process between samples. */
typedef struct {
    proc_sample_t last;  /* last full reading (last.t says when it was taken) */
    double tau_burst_ms; /* Ch5: exponential average of the CPU burst */
    double burst_ms;     /* CPU time since it last gave up the CPU by itself */
    double cpu_share, run_share, vol_ratio, d_state_share;
    unsigned d_hist;             /* last 10 samples, 1 bit each: was it in state D? */
    unsigned idle_ticks;         /* consecutive samples below the IDLE threshold */
    hr_class_t cls, pending_cls; /* hysteresis: committed class and candidate */
    hr_class_t prev_cls;         /* the class before cls */
    int pending_count;           /* equal candidate readings so far (class changes only) */
    bool changed;                /* got another class in this tick */
    bool young;                  /* not labelled yet, and followed since its birth */
    bool ours;                   /* the daemon itself, or a process that started it */
    bool denied;                 /* never to be changed: ours, PID 1 or on the deny list */
    bool shell;                  /* what it starts is a job of its own (spawner_never) */
    bool is_fg;                  /* the foreground app or a helper of it */
    bool spawner;                /* parent of many short CPU-bound jobs */
    bool of_spawner;             /* started by a spawner, directly or not: part of the same job */
    bool fresh;                  /* seen for the first time in this tick */
    bool hands_off;              /* the kernel does not let the daemon change it */
    struct change *change; /* what is different from before, NULL: nothing (owner: policy.c) */
    double credit_t[8];    /* ring of recent spawner credit times (CLOCK_MONOTONIC, s) */
    int n_credits;
    double job_t; /* when a job of this spawner was last seen */
} proc_state_t;

#endif /* HR_TYPES_H */
