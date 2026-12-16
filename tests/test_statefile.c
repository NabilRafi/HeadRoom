/* tests/test_statefile.c: what is written comes back, and a damaged file is noticed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "statefile.h"
#include "test.h"

static char dir[] = "/tmp/hr_test_state_XXXXXX";

static sched_settings_t settings(int nice, int policy, int cpu_a, int cpu_b)
{
    sched_settings_t s = {.nice = nice, .policy = policy};
    CPU_ZERO(&s.cpus);
    CPU_SET((size_t)cpu_a, &s.cpus);
    CPU_SET((size_t)cpu_b, &s.cpus);
    return s;
}

static void free_list(change_t **list, size_t n)
{
    for (size_t i = 0; i < n; i++)
        change_free(list[i]);
    free(list);
}

static void test_round_trip(void)
{
    change_t *out[3], **in;
    size_t n;
    sched_settings_t main_thread = settings(0, SCHED_OTHER, 0, 3);
    sched_settings_t other = settings(-11, SCHED_FIFO, 7, CPU_SETSIZE - 1);
    other.slice = 3000000;
    for (int i = 0; i < 3; i++) {
        out[i] = change_new(100 + i, 18446744073709551615ULL - (unsigned)i);
        CHECK(change_add_thread(out[i], 100 + i, &main_thread));
    }
    CHECK(change_add_thread(out[1], 200, &other));
    out[0]->cgroup = strdup("/user.slice/a b.scope"); /* blanks are allowed in names of cgroups */
    out[1]->cgroup = strdup("");                      /* the root cgroup */

    CHECK(statefile_read(dir, &in, &n) && n == 0); /* no file yet */
    CHECK(statefile_write(dir, out, 3));
    CHECK(statefile_read(dir, &in, &n) && n == 3);
    for (size_t i = 0; i < n; i++) {
        CHECK(in[i]->pid == out[i]->pid && in[i]->starttime == out[i]->starttime);
        CHECK(in[i]->from_file && in[i]->n_orig == out[i]->n_orig);
        for (size_t k = 0; k < in[i]->n_orig; k++) {
            const sched_settings_t *a = &in[i]->orig[k].s, *b = &out[i]->orig[k].s;
            CHECK(in[i]->orig[k].tid == out[i]->orig[k].tid && a->nice == b->nice);
            CHECK(a->policy == b->policy && a->slice == b->slice && CPU_EQUAL(&a->cpus, &b->cpus));
        }
    }
    CHECK(strcmp(in[0]->cgroup, "/user.slice/a b.scope") == 0 && in[0]->now.group);
    CHECK(strcmp(in[1]->cgroup, "") == 0 && in[1]->now.group);
    CHECK(in[2]->cgroup == NULL && !in[2]->now.group);
    free_list(in, n);
    for (int i = 0; i < 3; i++)
        change_free(out[i]);

    umask(0);
    CHECK(statefile_write(dir, NULL, 0)); /* nothing is changed: an empty list */
    char path[64];
    struct stat info;
    snprintf(path, sizeof(path), "%s/state", dir);
    CHECK(stat(path, &info) == 0 && (info.st_mode & 0777) == 0600); /* nobody else may write */
    CHECK(statefile_read(dir, &in, &n) && n == 0);
    statefile_remove(dir);
    CHECK(statefile_read(dir, &in, &n) && n == 0);
    statefile_remove(dir); /* removing it twice is fine */
}

static void test_damaged(void)
{
#define HEAD "headroom-state 1\n"
#define PROCESS "process 100 5 /user.slice\n"
#define THREAD "thread 100 0 0 0 f\n"
    static const char *const damaged[] = {
        "",
        "\n",
        "headroom-state 2\nend\n",
        HEAD,
        HEAD PROCESS THREAD,                           /* cut off */
        HEAD PROCESS "end\n",                          /* no thread */
        HEAD THREAD "end\n",                           /* no process */
        HEAD "process 1 5 -\nthread 1 0 0 0 f\nend\n", /* PID 1 is never touched */
        HEAD "process -1 5 -\nthread -1 0 0 0 f\nend\n",
        HEAD "process 100 5\n" THREAD "end\n",
        HEAD "process 100 5 user.slice\n" THREAD "end\n",
        HEAD PROCESS "thread 101 0 0 0 f\nend\n", /* the main thread is missing */
        HEAD PROCESS "thread 100 20 0 0 f\nend\n",
        HEAD PROCESS "thread 100 -21 0 0 f\nend\n",
        HEAD PROCESS "thread 100 0 0 0 0\nend\n", /* no CPU at all */
        HEAD PROCESS "thread 100 0 0 0 xyz\nend\n",
        HEAD PROCESS "thread 100 0 0 f\nend\n",
        HEAD "nonsense\nend\n"};
    char path[64];
    change_t **list;
    size_t n;
    snprintf(path, sizeof(path), "%s/state", dir);
    for (size_t i = 0; i < sizeof(damaged) / sizeof(damaged[0]); i++) {
        FILE *f = fopen(path, "w");
        CHECK(f != NULL && fputs(damaged[i], f) >= 0 && fclose(f) == 0);
        CHECK(!statefile_read(dir, &list, &n) && list == NULL && n == 0);
    }
    statefile_remove(dir);
}

static void test_lock(void)
{
    char deep[64];
    snprintf(deep, sizeof(deep), "%s/headroom", dir);
    int a = statefile_lock(deep);
    CHECK(a >= 0 && statefile_lock(deep) < 0);
    close(a);
    int b = statefile_lock(deep);
    CHECK(b >= 0);
    close(b);
}

int main(void)
{
    CHECK(mkdtemp(dir) != NULL);
    puts("  (messages about damaged files and a running daemon are expected here)");
    test_round_trip();
    test_damaged();
    test_lock();
    char command[64];
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    CHECK(system(command) == 0);
    return test_summary("test_statefile");
}
