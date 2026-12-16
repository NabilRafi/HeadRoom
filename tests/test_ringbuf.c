/*
 * tests/test_ringbuf.c: the bounded buffer (Ch6), first with one thread, then with a producer and a
 * consumer that pass 100,000 snapshots. n_kthreads serves as the number of a snapshot.
 */
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>

#include "ringbuf.h"
#include "test.h"
#include "util.h"

#define MANY 100000
#define FEWER 5000 /* across CPUs: in a virtual machine, waking another CPU takes a long time */

static ringbuf_t rb;
static const struct timespec at_once; /* 1970: the producer does not wait for a free slot */

static void put(size_t number, const struct timespec *until)
{
    snapshot_t snap = {.n_kthreads = number};
    ringbuf_put(&rb, &snap, until);
}

/* The number of the next snapshot, 0 if the buffer is closed. */
static size_t take(void)
{
    snapshot_t snap = {0};
    return ringbuf_take(&rb, &snap) ? snap.n_kthreads : 0;
}

static struct timespec in_ms(int ms)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return time_add_ms(now, ms);
}

static void test_first_in_first_out(void)
{
    CHECK(ringbuf_init(&rb));
    for (size_t round = 0; round < 10; round++) { /* goes around the end of the array */
        put(3 * round + 1, NULL);
        put(3 * round + 2, NULL);
        put(3 * round + 3, NULL);
        CHECK(take() == 3 * round + 1 && take() == 3 * round + 2 && take() == 3 * round + 3);
    }
    CHECK(ringbuf_dropped(&rb) == 0);
    ringbuf_destroy(&rb);
}

static void test_full_buffer_drops_the_oldest(void)
{
    CHECK(ringbuf_init(&rb));
    for (size_t i = 1; i <= 10; i++)
        put(i, &at_once);
    CHECK(ringbuf_dropped(&rb) == 6);
    CHECK(take() == 7 && take() == 8 && take() == 9 && take() == 10);

    for (size_t i = 1; i <= 4; i++)
        put(i, NULL);
    struct timespec until = in_ms(50); /* nobody takes anything: the producer waits this long */
    double start = now_s(CLOCK_MONOTONIC);
    put(5, &until);
    double waited = now_s(CLOCK_MONOTONIC) - start;
    CHECK(waited >= 0.045 && ringbuf_dropped(&rb) == 7 && take() == 2);
    ringbuf_destroy(&rb);
}

/* Memory goes around with the snapshots, so nobody has to allocate any on every tick. */
static void test_memory_is_used_again(void)
{
    CHECK(ringbuf_init(&rb));
    snapshot_t mine = {.procs = calloc(1, sizeof(proc_sample_t)), .cap_procs = 1}, got = {0};
    proc_sample_t *memory = mine.procs;
    CHECK(memory != NULL);
    ringbuf_put(&rb, &mine, NULL);
    CHECK(mine.procs == NULL); /* an empty slot had nothing to give back */
    CHECK(ringbuf_take(&rb, &got) && got.procs == memory);
    ringbuf_put(&rb, &got, NULL);
    ringbuf_destroy(&rb); /* frees it; ASan and valgrind would notice if not */
}

/* ---- two threads ---- */

typedef struct {
    size_t items;
    const struct timespec *until; /* for the producer */
    size_t slow_every;            /* the consumer pauses after so many snapshots, 0: never */
    size_t taken;
    bool in_order;
} work_t;

static void *produce(void *arg)
{
    const work_t *w = arg;
    for (size_t i = 1; i <= w->items; i++)
        put(i, w->until);
    return NULL;
}

static void *consume(void *arg)
{
    work_t *w = arg;
    size_t last = 0;
    w->in_order = true;
    while (last < w->items) {
        size_t number = take();
        w->in_order = w->in_order && number > last;
        last = number;
        w->taken++;
        if (w->slow_every > 0 && w->taken % w->slow_every == 0)
            usleep(100);
    }
    return NULL;
}

static void run_both(work_t *w)
{
    pthread_t producer, consumer;
    CHECK(ringbuf_init(&rb));
    CHECK(pthread_create(&producer, NULL, produce, w) == 0);
    CHECK(pthread_create(&consumer, NULL, consume, w) == 0);
    CHECK(pthread_join(producer, NULL) == 0 && pthread_join(consumer, NULL) == 0);
}

static void test_nothing_is_lost(size_t items)
{
    work_t w = {.items = items, .until = NULL};
    run_both(&w);
    CHECK(w.in_order && w.taken == items && ringbuf_dropped(&rb) == 0);
    ringbuf_destroy(&rb);
}

static void test_every_drop_is_counted(size_t items)
{
    work_t w = {.items = items, .until = &at_once, .slow_every = items / 50};
    run_both(&w);
    CHECK(w.in_order && w.taken < items && w.taken + ringbuf_dropped(&rb) == items);
    ringbuf_destroy(&rb);
}

/* ---- the end ---- */

static void *wait_for_one(void *arg)
{
    *(size_t *)arg = take();
    return NULL;
}

static void *put_one(void *arg)
{
    (void)arg;
    put(5, NULL);
    return NULL;
}

static void test_close_wakes_everybody(void)
{
    pthread_t thread;
    size_t number = 1;
    CHECK(ringbuf_init(&rb));
    CHECK(pthread_create(&thread, NULL, wait_for_one, &number) == 0); /* waits: it is empty */
    usleep(20000);
    ringbuf_close(&rb);
    CHECK(pthread_join(thread, NULL) == 0 && number == 0);
    ringbuf_destroy(&rb);

    CHECK(ringbuf_init(&rb));
    for (size_t i = 1; i <= 4; i++)
        put(i, NULL);
    CHECK(pthread_create(&thread, NULL, put_one, NULL) == 0); /* waits: it is full */
    usleep(20000);
    ringbuf_close(&rb);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(take() == 0); /* what is left over is not needed any more */
    ringbuf_destroy(&rb);
}

int main(void)
{
    test_first_in_first_out();
    test_full_buffer_drops_the_oldest();
    test_memory_is_used_again();
    test_close_wakes_everybody();
    test_nothing_is_lost(FEWER);
    test_every_drop_is_counted(FEWER);

    cpu_set_t one; /* the threads take turns on one CPU now, wherever the scheduler switches */
    CPU_ZERO(&one);
    CPU_SET((size_t)sched_getcpu(), &one);
    CHECK(sched_setaffinity(0, sizeof(one), &one) == 0);
    test_nothing_is_lost(MANY);
    test_every_drop_is_counted(4 * FEWER);
    return test_summary("test_ringbuf");
}
