/* daemon/util.h: small helpers that several modules need. */
#ifndef HR_UTIL_H
#define HR_UTIL_H

#include <stddef.h>
#include <time.h>

/* The time on one of the kernel's fixed clocks (CLOCK_MONOTONIC, _BOOTTIME, _REALTIME) in seconds.
 */
double now_s(clockid_t clk);

/*
 * Makes room for at least need items in the array v, which has room for *cap. Returns its new
 * address, or NULL if there is no memory; v is then still valid.
 */
void *grow(void *v, size_t *cap, size_t need, size_t item_size);

#endif /* HR_UTIL_H */
