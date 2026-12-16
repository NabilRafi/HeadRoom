/*
 * daemon/ringbuf.h: bounded buffer of snapshots between the sampler and the policy thread.
 *
 * Ch6 (synchronization): this is the bounded-buffer problem with one producer and one consumer. A
 * mutex protects the buffer, so only one thread at a time is in its critical section. Two condition
 * variables let a thread sleep until the other one has changed something: the consumer waits while
 * the buffer is empty, the producer while it is full.
 *
 * One thing differs from the textbook: the producer has a schedule to keep. It waits for a free
 * slot only until its next sample is due. Then it drops the oldest snapshot, because how the system
 * looks now matters more than how it looked a second ago.
 *
 * Snapshots are exchanged, not copied: whoever hands over a full one gets an old one back and can
 * use its memory again. So there is a fixed number of them, and no tick has to allocate memory.
 */
#ifndef HR_RINGBUF_H
#define HR_RINGBUF_H

#include <pthread.h>
#include <time.h>

#include "hr_types.h"

#define RINGBUF_SLOTS 4

typedef struct {
    pthread_mutex_t lock; /* protects everything below */
    pthread_cond_t not_empty, not_full;
    snapshot_t slot[RINGBUF_SLOTS];
    size_t first, count; /* the full slots: count of them, starting with the oldest */
    bool closed;
    unsigned long dropped;
} ringbuf_t;

/* Returns false (logged) if the system has no resources left. */
bool ringbuf_init(ringbuf_t *rb);

/* Nobody may be using the buffer any more. */
void ringbuf_destroy(ringbuf_t *rb);

/*
 * Producer: hands over *snap and gets an old snapshot for it. If the buffer is still full at the
 * time *until (CLOCK_MONOTONIC), drops the oldest snapshot; NULL: waits as long as it takes.
 */
void ringbuf_put(ringbuf_t *rb, snapshot_t *snap, const struct timespec *until);

/* Consumer: waits for the next snapshot and exchanges it for *snap. False: the buffer is closed. */
bool ringbuf_take(ringbuf_t *rb, snapshot_t *snap);

/* From now on nobody waits any more, and what is in the buffer is not needed. */
void ringbuf_close(ringbuf_t *rb);

/* How many snapshots have been dropped so far. */
unsigned long ringbuf_dropped(ringbuf_t *rb);

#endif /* HR_RINGBUF_H */
