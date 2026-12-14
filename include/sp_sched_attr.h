/*
 * include/sp_sched_attr.h: our copy of the kernel's struct sched_attr (see sched_setattr(2)).
 *
 * Ch5 (CPU scheduling): sched_setattr(2) sets a thread's scheduling policy (SCHED_OTHER,
 * SCHED_BATCH, ...) and, for the fair policies, its nice value, in one system call.
 *
 * Why a prefixed copy: glibc had no sched_setattr() wrapper before 2.41 (Ubuntu 24.04 ships
 * 2.39), so we call it through syscall(SYS_sched_setattr, ...). glibc >= 2.41 and the kernel's
 * <linux/sched/types.h> both define "struct sched_attr", so an unprefixed copy would not compile
 * next to them. The layout is the kernel ABI (SCHED_ATTR_SIZE_VER1, 56 bytes) and is the same on
 * x86_64 and aarch64; tests/test_sched_attr.c checks it field by field against the kernel header
 * and the running kernel. The sp_sched_setattr()/sp_sched_getattr() wrappers come in Phase 4.
 */
#ifndef SP_SCHED_ATTR_H
#define SP_SCHED_ATTR_H

#include <stdint.h>

#define SP_SCHED_ATTR_SIZE_VER1 56 /* kernel's SCHED_ATTR_SIZE_VER1 (adds util_min/max) */

struct sp_sched_attr {
    uint32_t size;           /* sizeof(struct sp_sched_attr): tells the kernel our version */
    uint32_t sched_policy;   /* SCHED_OTHER, SCHED_BATCH, SCHED_IDLE, ... */
    uint64_t sched_flags;    /* SCHED_FLAG_* */
    int32_t sched_nice;      /* nice value, for the fair policies (OTHER, BATCH) */
    uint32_t sched_priority; /* real-time priority: SchedPilot never uses RT policies */
    uint64_t sched_runtime;  /* SCHED_DEADLINE parameters (never used by SchedPilot) */
    uint64_t sched_deadline;
    uint64_t sched_period;
    uint32_t sched_util_min; /* utilization clamping hints (not used) */
    uint32_t sched_util_max;
};

_Static_assert(sizeof(struct sp_sched_attr) == SP_SCHED_ATTR_SIZE_VER1,
               "struct sp_sched_attr must match the kernel's struct sched_attr (56 bytes)");

#endif /* SP_SCHED_ATTR_H */
