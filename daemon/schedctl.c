/* daemon/schedctl.c: see schedctl.h. */
#include "schedctl.h"

#include <errno.h>
#include <linux/capability.h>
#include <sys/resource.h>

#include "hr_sched_attr.h"
#include "log.h"

static unsigned long changes;

bool schedctl_is_fair(int policy)
{
    return policy == SCHED_OTHER || policy == SCHED_BATCH;
}

/*
 * Since kernel 6.12 a program can choose its own time slice. The kernel reports the slice of every
 * thread but not whether it was chosen, so the one of the daemon itself serves as the default.
 */
static unsigned long long default_slice(void)
{
    static unsigned long long slice;
    struct hr_sched_attr attr;
    if (slice == 0 && hr_sched_getattr(0, &attr) == 0)
        slice = attr.sched_runtime;
    return slice;
}

int schedctl_get(pid_t tid, sched_settings_t *out)
{
    struct hr_sched_attr attr;
    if (hr_sched_getattr(tid, &attr) != 0 ||
        sched_getaffinity(tid, sizeof(out->cpus), &out->cpus) != 0)
        return errno;
    out->nice = attr.sched_nice;
    out->policy = (int)attr.sched_policy;
    out->flags = attr.sched_flags;
    out->slice = attr.sched_runtime != default_slice() ? attr.sched_runtime : 0;
    return 0;
}

int schedctl_set(pid_t tid, const sched_settings_t *now, const sched_settings_t *want)
{
    if (tid <= 1 || !schedctl_is_fair(want->policy))
        return EINVAL;
    if (want->policy != now->policy) {
        /* sets the nice value as well */
        struct hr_sched_attr attr = {.sched_policy = (uint32_t)want->policy,
                                     .sched_flags = now->flags,
                                     .sched_nice = want->nice,
                                     .sched_runtime = now->slice};
        if (hr_sched_setattr(tid, &attr) != 0)
            return errno;
        changes++;
    } else if (want->nice != now->nice) {
        if (setpriority(PRIO_PROCESS, (id_t)tid, want->nice) != 0)
            return errno;
        changes++;
    }
    if (!CPU_EQUAL(&want->cpus, &now->cpus)) {
        if (sched_setaffinity(tid, sizeof(want->cpus), &want->cpus) != 0)
            return errno;
        changes++;
    }
    return 0;
}

unsigned long schedctl_count(void)
{
    return changes;
}

bool schedctl_can_raise(void)
{
    struct __user_cap_header_struct header = {.version = _LINUX_CAPABILITY_VERSION_3};
    struct __user_cap_data_struct data[_LINUX_CAPABILITY_U32S_3] = {{0}};
    if (syscall(SYS_capget, &header, data) != 0) {
        log_error(errno, 0, "cannot read the capabilities of the daemon");
        return false;
    }
    return (data[CAP_TO_INDEX(CAP_SYS_NICE)].effective & CAP_TO_MASK(CAP_SYS_NICE)) != 0;
}
