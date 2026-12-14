/*
 * tests/test_sched_attr.c: struct hr_sched_attr must be exactly the kernel's struct sched_attr.
 *
 * Ch5 link: the policy engine changes scheduling policy and nice with sched_setattr(2), which
 * reads this struct from our memory; a wrong field offset would set the wrong value. Checked two
 * ways, on whichever architecture runs the test (x86_64 or aarch64):
 *  1. against the kernel's own header <linux/sched/types.h>, field by field;
 *  2. against the running kernel: sched_getattr(2) on this process (read-only, changes nothing)
 *     must report the same policy and nice value as sched_getscheduler(2) and getpriority(2).
 * This file deliberately avoids <sched.h>, whose definitions can clash with the kernel header.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <linux/sched/types.h> /* the kernel's struct sched_attr, used only for comparison */

#include "hr_sched_attr.h"
#include "test.h"

#ifndef SYS_sched_setattr
#error "SYS_sched_setattr missing from <sys/syscall.h>: kernel too old for sched_setattr(2)"
#endif

/* Same offset and size as the kernel's field. */
#define CHECK_FIELD(f)                                                                             \
    do {                                                                                           \
        CHECK(offsetof(struct hr_sched_attr, f) == offsetof(struct sched_attr, f));                \
        CHECK(sizeof(((struct hr_sched_attr *)0)->f) == sizeof(((struct sched_attr *)0)->f));      \
    } while (0)

static void test_layout_matches_kernel_header(void)
{
    CHECK(sizeof(struct hr_sched_attr) == HR_SCHED_ATTR_SIZE_VER1);
    CHECK(sizeof(struct hr_sched_attr) == sizeof(struct sched_attr));
    CHECK(HR_SCHED_ATTR_SIZE_VER1 == SCHED_ATTR_SIZE_VER1);
    CHECK_FIELD(size);
    CHECK_FIELD(sched_policy);
    CHECK_FIELD(sched_flags);
    CHECK_FIELD(sched_nice);
    CHECK_FIELD(sched_priority);
    CHECK_FIELD(sched_runtime);
    CHECK_FIELD(sched_deadline);
    CHECK_FIELD(sched_period);
    CHECK_FIELD(sched_util_min);
    CHECK_FIELD(sched_util_max);
}

/* Read-only round trip through the running kernel, via the arch's own SYS_* numbers. */
static void test_getattr_matches_running_kernel(void)
{
    struct hr_sched_attr attr = {0};
    long rc = syscall(SYS_sched_getattr, 0, &attr, sizeof(attr), 0);
    CHECK(rc == 0);
    CHECK(attr.size == HR_SCHED_ATTR_SIZE_VER1);

    long policy = syscall(SYS_sched_getscheduler, 0);
    CHECK(policy >= 0);
    CHECK(attr.sched_policy == (uint32_t)policy);

    errno = 0; /* getpriority() may legitimately return -1, so errno tells errors apart */
    int nice = getpriority(PRIO_PROCESS, 0);
    CHECK(errno == 0);
    CHECK(attr.sched_nice == nice);
}

int main(void)
{
    test_layout_matches_kernel_header();
    test_getattr_matches_running_kernel();
    return test_summary("test_sched_attr");
}
