/* daemon/util.h: small helpers that several modules need. */
#ifndef HR_UTIL_H
#define HR_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/* The time on one of the kernel's fixed clocks (CLOCK_MONOTONIC, _BOOTTIME, _REALTIME) in seconds.
 */
double now_s(clockid_t clk);

struct timespec time_add_ms(struct timespec t, int ms);

/*
 * Ch4 (thread cancellation): may another thread end this one now? Every thread starts with a "yes",
 * switches it off at once and allows it only around a call that may wait for a long time. So no
 * thread can end in the middle of its work. (Cancellation is deferred: even then it happens only
 * inside of certain calls, such as read().)
 */
void allow_cancel(bool yes);

/*
 * Makes room for at least need items in the array v, which has room for *cap. Returns its new
 * address, or NULL if there is no memory; v is then still valid.
 */
void *grow(void *v, size_t *cap, size_t need, size_t item_size);

/* Reads a whole number from min to max, e.g. the value of an option. False if text is not one. */
bool parse_int(const char *text, int min, int max, int *out);

#endif /* HR_UTIL_H */
