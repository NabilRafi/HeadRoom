/*
 * daemon/cgroup.h: a cgroup with a small CPU weight for background work (SPEC F4).
 *
 * Ch5 (CPU scheduling): a nice value only ranks the threads of one cgroup. The kernel first divides
 * the CPU between the cgroups, by their cpu.weight, and every login session is a cgroup of its own
 * with the weight 100. A heavy job in another session therefore gets half of the CPU, even with the
 * worst nice value. The daemon's group, /sys/fs/cgroup/headroom, stands next to all the others with
 * a small weight, so what is in it comes behind everything else on the machine.
 */
#ifndef HR_CGROUP_H
#define HR_CGROUP_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct {
    char mount[64];   /* /sys/fs/cgroup */
    char name[32];    /* /headroom: its path as in /proc/[pid]/cgroup */
    bool enabled_cpu; /* the daemon has switched the CPU controller on */
} cgroup_t;

#define CGROUP_MOUNT "/sys/fs/cgroup"
#define CGROUP_NAME "/headroom"

/* Creates the group with this cpu.weight (default of all groups: 100). Returns false (logged) if
 * the machine or the privileges of the daemon do not allow that. */
bool cgroup_open(cgroup_t *g, const char *mount, const char *name, int weight);

/* Removes the group. It must be empty. */
void cgroup_close(cgroup_t *g);

/* The cgroup of a process on the heap, e.g. "/user.slice/user-1000.slice/session-2.scope", or NULL.
 */
char *cgroup_of(pid_t pid);

/*
 * The same, but only if the daemon may take the process out of it: from a login session, an app or
 * the root cgroup (""). A system service or a container stays where it is (NULL), because limits
 * such as its maximum of memory belong to its group.
 */
char *cgroup_to_leave(pid_t pid);

/* Is the process in the group of the daemon? */
bool cgroup_has(const cgroup_t *g, pid_t pid);

/* The PIDs in the group on the heap; *n = 0 if there are none. */
pid_t *cgroup_members(const cgroup_t *g, size_t *n);

/* Moves a process with all its threads into the group. Returns 0 or an errno value. */
int cgroup_take(const cgroup_t *g, pid_t pid);

/*
 * Moves a process back to the cgroup *to, "" being the root. If that one is gone, the process goes
 * to the root cgroup (logged). Returns 0 or an errno value.
 */
int cgroup_give_back(const cgroup_t *g, pid_t pid, const char *to);

#endif /* HR_CGROUP_H */
