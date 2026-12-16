/*
 * daemon/schedctl.h: reads and changes how the kernel schedules one thread.
 *
 * Ch5 (CPU scheduling): a thread has a policy (SCHED_OTHER, SCHED_BATCH, ...), a nice value, which
 * decides how large its share of the CPU is, and a set of CPUs on which it may run (affinity).
 * Ch4 (threads): Linux schedules threads, so every system call here changes a single one. A
 * program with 20 threads takes 20 calls.
 *
 * Nothing else in Headroom changes the scheduling of another program.
 */
#ifndef HR_SCHEDCTL_H
#define HR_SCHEDCTL_H

#include "hr_types.h"

/* Is this one of the policies that the daemon works with? It leaves threads alone that run under a
 * real-time policy, and under SCHED_IDLE, which is below everything that the daemon would set. */
bool schedctl_is_fair(int policy);

/* Reads the settings of a thread. Returns 0 or an errno value (ESRCH: it has exited). */
int schedctl_get(pid_t tid, sched_settings_t *out);

/*
 * Changes a thread from the settings *now, which it has at the moment, to *want. Makes a system
 * call only for what differs. Returns 0 or an errno value.
 *
 * This is also the last line of defence, whatever goes wrong elsewhere. It refuses every policy but
 * SCHED_OTHER and SCHED_BATCH, so the daemon can never hand out real-time priority, and it refuses
 * to touch PID 1 and TID 0 (which would mean the daemon itself).
 */
int schedctl_set(pid_t tid, const sched_settings_t *now, const sched_settings_t *want);

/* How many system calls have changed something so far. */
unsigned long schedctl_count(void);

/* May this process raise priorities (root, or the capability CAP_SYS_NICE)? */
bool schedctl_can_raise(void);

#endif /* HR_SCHEDCTL_H */
