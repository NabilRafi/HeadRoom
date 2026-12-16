/*
 * daemon/ringbuf.c: see ringbuf.h.
 *
 * Ch6: every wait is a loop, because a thread that wakes up has to look again: wake-ups can happen
 * without a reason, and somebody else may have been faster. pthread_cond_wait() gives the mutex
 * back while the thread sleeps and takes it again before it returns. Calls on a mutex or a
 * condition variable that has been set up properly cannot fail, so their results are not checked.
 */
#include "ringbuf.h"

#include <errno.h>

#include "log.h"
#include "sampler.h"

bool ringbuf_init(ringbuf_t *rb)
{
    pthread_condattr_t attr;
    *rb = (ringbuf_t){.count = 0};
    int err = pthread_condattr_init(&attr);
    if (err == 0)
        err = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC); /* nobody can set this clock */
    if (err == 0)
        err = pthread_mutex_init(&rb->lock, NULL);
    if (err == 0)
        err = pthread_cond_init(&rb->not_empty, &attr);
    if (err == 0)
        err = pthread_cond_init(&rb->not_full, &attr);
    pthread_condattr_destroy(&attr);
    if (err != 0)
        log_error(err, 0, "cannot create the buffer for snapshots");
    return err == 0;
}

void ringbuf_destroy(ringbuf_t *rb)
{
    for (size_t i = 0; i < RINGBUF_SLOTS; i++)
        snapshot_free(&rb->slot[i]);
    pthread_cond_destroy(&rb->not_full);
    pthread_cond_destroy(&rb->not_empty);
    pthread_mutex_destroy(&rb->lock);
}

static void exchange(snapshot_t *a, snapshot_t *b)
{
    snapshot_t old = *a;
    *a = *b;
    *b = old;
}

/* Waits for a free slot, but not longer than until the given time. The caller holds the mutex. */
static void wait_for_room(ringbuf_t *rb, const struct timespec *until)
{
    int err = 0;
    while (rb->count == RINGBUF_SLOTS && !rb->closed && err != ETIMEDOUT) {
        if (until != NULL)
            err = pthread_cond_timedwait(&rb->not_full, &rb->lock, until);
        else
            pthread_cond_wait(&rb->not_full, &rb->lock);
    }
}

void ringbuf_put(ringbuf_t *rb, snapshot_t *snap, const struct timespec *until)
{
    pthread_mutex_lock(&rb->lock);
    wait_for_room(rb, until);
    if (rb->count == RINGBUF_SLOTS) { /* still full: the oldest one makes room */
        rb->first = (rb->first + 1) % RINGBUF_SLOTS;
        rb->count--;
        rb->dropped++;
    }
    exchange(snap, &rb->slot[(rb->first + rb->count) % RINGBUF_SLOTS]);
    rb->count++;
    pthread_cond_signal(&rb->not_empty);
    pthread_mutex_unlock(&rb->lock);
}

bool ringbuf_take(ringbuf_t *rb, snapshot_t *snap)
{
    pthread_mutex_lock(&rb->lock);
    while (rb->count == 0 && !rb->closed)
        pthread_cond_wait(&rb->not_empty, &rb->lock);
    bool open = !rb->closed;
    if (open) {
        exchange(snap, &rb->slot[rb->first]);
        rb->first = (rb->first + 1) % RINGBUF_SLOTS;
        rb->count--;
        pthread_cond_signal(&rb->not_full);
    }
    pthread_mutex_unlock(&rb->lock);
    return open;
}

void ringbuf_close(ringbuf_t *rb)
{
    pthread_mutex_lock(&rb->lock);
    rb->closed = true;
    pthread_cond_broadcast(&rb->not_empty);
    pthread_cond_broadcast(&rb->not_full);
    pthread_mutex_unlock(&rb->lock);
}

unsigned long ringbuf_dropped(ringbuf_t *rb)
{
    pthread_mutex_lock(&rb->lock);
    unsigned long n = rb->dropped;
    pthread_mutex_unlock(&rb->lock);
    return n;
}
