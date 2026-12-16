/* daemon/util.c: see util.h. */
#include "util.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>

double now_s(clockid_t clk)
{
    struct timespec ts = {0};
    clock_gettime(clk, &ts); /* cannot fail for the fixed clocks */
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

struct timespec time_add_ms(struct timespec t, int ms)
{
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_nsec -= 1000000000L;
        t.tv_sec++;
    }
    return t;
}

void allow_cancel(bool yes)
{
    int before;
    pthread_setcancelstate(yes ? PTHREAD_CANCEL_ENABLE : PTHREAD_CANCEL_DISABLE, &before);
}

void *grow(void *v, size_t *cap, size_t need, size_t item_size)
{
    if (need <= *cap)
        return v;
    size_t n = *cap ? *cap : 16;
    while (n < need)
        n *= 2;
    void *bigger = realloc(v, n * item_size);
    if (bigger != NULL)
        *cap = n;
    return bigger;
}

bool parse_int(const char *text, int min, int max, int *out)
{
    char *end;
    errno = 0;
    long v = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno != 0 || v < min || v > max)
        return false;
    *out = (int)v;
    return true;
}
