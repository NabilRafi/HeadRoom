/*
 * include/hr_sched_attr.h: our copy of the kernel's struct sched_attr (see sched_setattr(2)).
 *
 * Ch5 (CPU scheduling): sched_setattr(2) sets a thread's scheduling policy (SCHED_OTHER,
 * SCHED_BATCH, ...) and, for the fair policies, its nice value, in one system call.
 *
 * Why a prefixed copy: glibc had no sched_setattr() wrapper before 2.41 (Ubuntu 24.04 ships
 * 2.39), so we call it through syscall(SYS_sched_setattr, ...). glibc >= 2.41 and the kernel's
 * <linux/sched/types.h> both define "struct sched_attr", so an unprefixed copy would not compile
 * next to them. The layout is the kernel ABI (SCHED_ATTR_SIZE_VER1, 56 bytes) and is the same on
 * x86_64 and aarch64; tests/test_sched_attr.c checks it field by field against the kernel header
 * and the running kernel.
 */
#ifndef HR_SCHED_ATTR_H
#define HR_SCHED_ATTR_H

#include <stdint.h>
#include <sys/syscall.h> /* SYS_*: the numbers differ between architectures */
#include <sys/types.h>
#include <unistd.h>

#define HR_SCHED_ATTR_SIZE_VER1 56 /* kernel's SCHED_ATTR_SIZE_VER1 (adds util_min/max) */

struct hr_sched_attr {
    uint32_t size;           /* sizeof(struct hr_sched_attr): tells the kernel our version */
    uint32_t sched_policy;   /* SCHED_OTHER, SCHED_BATCH, SCHED_IDLE, ... */
    uint64_t sched_flags;    /* SCHED_FLAG_* */
    int32_t sched_nice;      /* nice value, for the fair policies (OTHER, BATCH) */
    uint32_t sched_priority; /* real-time priority: Headroom never uses RT policies */
    uint64_t sched_runtime;  /* fair policies, since kernel 6.12: the time slice, 0 = default */
    uint64_t sched_deadline; /* this and the next one: SCHED_DEADLINE (never used) */
    uint64_t sched_period;
    uint32_t sched_util_min; /* utilization clamping hints (not used) */
    uint32_t sched_util_max;
};

_Static_assert(sizeof(struct hr_sched_attr) == HR_SCHED_ATTR_SIZE_VER1,
               "struct hr_sched_attr must match the kernel's struct sched_attr (56 bytes)");

/*
 * Both act on one thread; tid 0 is the calling one. They return 0, or -1 with errno set.
 */
static inline int hr_sched_setattr(pid_t tid, struct hr_sched_attr *attr)
{
    attr->size = sizeof(*attr);
    return (int)syscall(SYS_sched_setattr, tid, attr, 0U);
}

static inline int hr_sched_getattr(pid_t tid, struct hr_sched_attr *attr)
{
    *attr = (struct hr_sched_attr){0};
    return (int)syscall(SYS_sched_getattr, tid, attr, (unsigned)sizeof(*attr), 0U);
}

#endif /* HR_SCHED_ATTR_H */
