/*
 * daemon/procparse.h: turns the text of /proc files into numbers.
 *
 * Pure functions: text in, numbers out, no files and no global state, so tests/test_procparse.c can
 * feed them captured files and hostile input. Every function returns 0, or -1 if the text is not
 * what the kernel writes; the output may then be partly filled in and must not be used.
 */
#ifndef HR_PROCPARSE_H
#define HR_PROCPARSE_H

#include "hr_types.h"

/*
 * /proc/[pid]/stat: pid, comm, state, ppid, flags, utime, stime, nice, num_threads, starttime,
 * processor and policy. The other members of *out are left alone.
 */
int procparse_stat(const char *text, proc_sample_t *out);

/* /proc/[pid]/schedstat: time on a CPU, time waiting in a run queue (both ns), timeslices run. */
int procparse_schedstat(const char *text, unsigned long long *run_ns, unsigned long long *wait_ns,
                        unsigned long long *slices);

/* /proc/[pid]/status: voluntary and involuntary context switches. */
int procparse_switches(const char *text, unsigned long long *vol, unsigned long long *nonvol);

/*
 * /proc/stat: busy and total time of all CPUs together (*all) and of each CPU (cpus[0..max-1],
 * indexed by CPU number). *n_cpus becomes the highest CPU number seen plus one; a CPU that is
 * offline has total = 0.
 */
int procparse_cpu_ticks(const char *text, cpu_ticks_t *all, cpu_ticks_t *cpus, int max,
                        int *n_cpus);

/* /proc/pressure/cpu: "some avg10", the % of the last 10 s in which a task waited for a CPU. */
int procparse_psi(const char *text, double *some_avg10);

/* /proc/loadavg: the PID that was handed out last, to a process or a thread. */
int procparse_last_pid(const char *text, pid_t *last);

#endif /* HR_PROCPARSE_H */
