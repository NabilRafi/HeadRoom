/*
 * tests/test.h: a tiny test harness (CLAUDE.md: plain C test binaries, no external framework).
 *
 * CHECK(cond) counts a check and reports a failure with file and line; test_summary() prints one
 * line and returns the exit status for main (0 when every check passed).
 */
#ifndef SP_TEST_H
#define SP_TEST_H

#include <stdio.h>

static int sp_checks_run;
static int sp_checks_failed;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        sp_checks_run++;                                                                           \
        if (!(cond)) {                                                                             \
            sp_checks_failed++;                                                                    \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                      \
        }                                                                                          \
    } while (0)

static inline int test_summary(const char *name)
{
    printf("%-22s %s: %d/%d checks passed\n", name, sp_checks_failed ? "FAIL" : "ok",
           sp_checks_run - sp_checks_failed, sp_checks_run);
    return sp_checks_failed ? 1 : 0;
}

#endif /* SP_TEST_H */
