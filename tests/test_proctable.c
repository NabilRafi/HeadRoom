/* tests/test_proctable.c: the daemon's memory of the processes. */
#include "proctable.h"
#include "test.h"

static void test_remembers_and_forgets(void)
{
    proctable_t *t = proctable_new();
    bool is_new;
    proctable_begin(t);
    proc_state_t *a = proctable_see(t, 100, 5000, &is_new);
    CHECK(a != NULL && is_new && a->last.pid == 100 && a->last.starttime == 5000);
    CHECK(a->cls == HR_CLASS_UNKNOWN && a->tau_burst_ms == 0);
    a->tau_burst_ms = 42;
    proctable_see(t, 100 + 1024, 5000, &is_new); /* the same bucket */
    CHECK(is_new);
    proctable_end(t);
    CHECK(proctable_count(t) == 2);

    proctable_begin(t);
    CHECK(proctable_see(t, 100, 5000, &is_new) == a && !is_new && a->tau_burst_ms == 42);
    proctable_end(t); /* 1124 was not seen: it has exited */
    CHECK(proctable_count(t) == 1 && proctable_find(t, 1124) == NULL);
    CHECK(proctable_find(t, 100) == a);

    proctable_begin(t);
    proctable_end(t);
    CHECK(proctable_count(t) == 0 && proctable_find(t, 100) == NULL);
    proctable_free(t);
    proctable_free(NULL);
}

/* The PID has a new owner: it must not get the memory of the old one. */
static void test_recycled_pid(void)
{
    proctable_t *t = proctable_new();
    bool is_new;
    proctable_begin(t);
    proctable_see(t, 100, 5000, &is_new)->spawner = true;
    proctable_end(t);
    proctable_begin(t);
    proc_state_t *b = proctable_see(t, 100, 9000, &is_new);
    CHECK(is_new && !b->spawner);
    CHECK(proctable_find(t, 100) == b); /* also before the old one is forgotten */
    proctable_end(t);
    CHECK(proctable_count(t) == 1 && proctable_find(t, 100) == b);
    proctable_free(t);
}

static void add_pid(proc_state_t *st, void *sum)
{
    *(int *)sum += st->last.pid;
}

static void test_says_who_is_forgotten(void)
{
    proctable_t *t = proctable_new();
    bool is_new;
    int forgotten = 0; /* sum of the PIDs */
    proctable_on_forget(t, add_pid, &forgotten);
    proctable_begin(t);
    proctable_see(t, 1, 5, &is_new);
    proctable_see(t, 20, 5, &is_new);
    proctable_end(t);
    proctable_begin(t);
    proctable_see(t, 1, 5, &is_new);
    proctable_end(t);
    CHECK(forgotten == 20);
    proctable_free(t);
    CHECK(forgotten == 21);
}

static void test_many(void)
{
    proctable_t *t = proctable_new();
    bool is_new;
    for (int round = 0; round < 3; round++) {
        proctable_begin(t);
        for (pid_t pid = 1; pid <= 5000; pid++) {
            if (round == 1 && pid % 3 != 0)
                continue;
            proc_state_t *st = proctable_see(t, pid, (unsigned long long)pid * 7, &is_new);
            CHECK(is_new == (round == 0 || (round == 2 && pid % 3 != 0)));
            CHECK(st->last.pid == pid);
        }
        proctable_end(t);
        size_t seen = 0;
        for (size_t pos = 0; proctable_next(t, &pos) != NULL;)
            seen++;
        CHECK(seen == (round == 1 ? 1666 : 5000) && seen == proctable_count(t));
    }
    proctable_free(t);
}

int main(void)
{
    test_remembers_and_forgets();
    test_recycled_pid();
    test_says_who_is_forgotten();
    test_many();
    return test_summary("test_proctable");
}
