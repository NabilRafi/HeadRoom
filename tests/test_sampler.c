/*
 * tests/test_sampler.c: the sampler against a /proc tree and a CPU clock that the test controls (so
 * that PIDs can be recycled and threads can exit exactly when we want), and then against the real
 * /proc with a real multithreaded process. Run from the top of the repository.
 */
#include <errno.h>
#include <ftw.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sampler.h"
#include "test.h"

#define PERIOD_MS 200 /* a full reading is due every 25 ticks, when (tick + pid) % 25 == 0 */
#define MS 1000000ULL

/* ---- a fake /proc and a fake CPU clock --------------------------------------------------------
 */

static char root[64];
static struct {
    pid_t pid;
    unsigned long long ns;
} clocks[16];

static void set_clock(pid_t pid, unsigned long long ns)
{
    for (size_t i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++)
        if (clocks[i].pid == pid || clocks[i].pid == 0) {
            clocks[i].pid = pid;
            clocks[i].ns = ns;
            return;
        }
}

static int fake_cpu_time(pid_t pid, clockid_t *clk, unsigned long long *ns)
{
    (void)clk;
    for (size_t i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++)
        if (clocks[i].pid == pid) {
            *ns = clocks[i].ns;
            return 0;
        }
    return ESRCH;
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    (void)st, (void)type, (void)ftw;
    return remove(path);
}

static void remove_tree(const char *path)
{
    nftw(path, remove_one, 16, FTW_DEPTH | FTW_PHYS);
}

/* Writes root/<id>/<name>, or root/<id>/task/<tid>/<name> if tid is not 0. */
static void put(pid_t pid, pid_t tid, const char *name, const char *fmt, ...)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/%d", root, pid);
    mkdir(path, 0755);
    if (tid != 0) {
        snprintf(path, sizeof(path), "%s/%d/task", root, pid);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/%d/task/%d", root, pid, tid);
        mkdir(path, 0755);
    }
    strncat(path, "/", sizeof(path) - strlen(path) - 1);
    strncat(path, name, sizeof(path) - strlen(path) - 1);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f == NULL)
        return;
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fclose(f);
}

static void put_stat(pid_t pid, unsigned long flags, int nice, int threads, int starttime)
{
    put(pid, 0, "stat",
        "%d (p%d) S 1 1 1 0 -1 %lu 0 0 0 0 0 0 0 0 20 %d %d 0 %d 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
        "17 "
        "2 0 0 0 0 0\n",
        pid, pid, flags, nice, threads, starttime);
}

static void put_counts(pid_t pid, pid_t tid, unsigned long long run_ms, int slices, int vol)
{
    put(pid, tid, "schedstat", "%llu %llu %d\n", run_ms * MS, run_ms * MS / 2, slices);
    put(pid, tid, "status",
        "Name:\tx\nvoluntary_ctxt_switches:\t%d\nnonvoluntary_ctxt_switches:\t%d\n", vol,
        slices - vol);
}

static sampler_t *begin(void)
{
    snprintf(root, sizeof(root), "/tmp/hr_test_sampler_XXXXXX");
    CHECK(mkdtemp(root) != NULL);
    memset(clocks, 0, sizeof(clocks));
    sampler_t *s = sampler_new(root, PERIOD_MS, fake_cpu_time);
    CHECK(s != NULL);
    return s;
}

static void end(sampler_t *s, snapshot_t *snap)
{
    sampler_free(s);
    snapshot_free(snap);
    remove_tree(root);
}

static const proc_sample_t *find(const snapshot_t *snap, pid_t pid)
{
    static const proc_sample_t none;
    for (size_t i = 0; i < snap->n_procs; i++)
        if (snap->procs[i].pid == pid)
            return &snap->procs[i];
    return &none;
}

/* ---- tests ------------------------------------------------------------------------------------
 */

static void test_captured_proc(void)
{
    memset(clocks, 0, sizeof(clocks));
    set_clock(1, 10155971997);
    set_clock(2384, 2249299);
    set_clock(2385, 2043147952);
    snapshot_t snap = {0};
    sampler_t *s = sampler_new("tests/fixtures/proc", PERIOD_MS, fake_cpu_time);
    CHECK(sampler_sample(s, &snap) == 0);

    CHECK(snap.n_cpus == 4);
    CHECK(snap.cpu_all.busy == 7839);
    CHECK(snap.psi_cpu_avg10 > 0.07);
    CHECK(snap.n_kthreads == 2); /* kthreadd and the kworker are counted, not reported */
    CHECK(snap.n_procs == 3 && snap.n_detailed == 3);
    CHECK(snap.procs[0].pid == 1 && snap.procs[1].pid == 2384 && snap.procs[2].pid == 2385);

    /* spin4: the main thread ran for 1.2 ms, its 4 siblings for about 510 ms each */
    const proc_sample_t *p = find(&snap, 2385);
    CHECK(p->run_ns == 2043147952ULL);
    CHECK(p->wait_ns == 7994580ULL);
    CHECK(p->slices == 73);
    CHECK(p->vol_cs == 6 && p->nonvol_cs == 67);

    CHECK(sampler_sample(s, &snap) == 0); /* nothing has run since */
    CHECK(snap.n_procs == 3 && snap.n_detailed == 0 && snap.n_kthreads == 2);
    CHECK(find(&snap, 2385)->run_ns == 2043147952ULL);
    sampler_free(s);
    snapshot_free(&snap);
}

static void test_reads_in_full_only_what_ran(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 10, 4, 3);
    set_clock(101, 10 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_detailed == 1 && find(&snap, 101)->run_ns == 10 * MS);

    /* Below 1% of the period (2 ms): the files are not opened, only the clock is read. */
    put_counts(101, 0, 11, 5, 4);
    set_clock(101, 11 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    const proc_sample_t *p = find(&snap, 101);
    CHECK(!p->detailed && p->run_ns == 10 * MS && p->cpu_ns == 11 * MS);

    /* Small amounts add up: 2 ms since the last full reading. */
    put_counts(101, 0, 12, 6, 4);
    set_clock(101, 12 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    p = find(&snap, 101);
    CHECK(p->detailed && p->run_ns == 12 * MS && p->wait_ns == 6 * MS);
    CHECK(p->slices == 6 && p->vol_cs == 4 && p->nonvol_cs == 2);
    end(s, &snap);
}

static void test_everything_is_read_every_5s(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 10, 4, 3);
    set_clock(101, 10 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    put_stat(101, 0, 5, 1, 500); /* somebody calls renice on a sleeping process */
    int full = 0, ticks_until_seen = 0;
    for (int i = 1; i <= 50; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        full += find(&snap, 101)->detailed;
        if (ticks_until_seen == 0 && find(&snap, 101)->nice == 5)
            ticks_until_seen = i;
    }
    CHECK(full == 2); /* 50 ticks = 10 s */
    CHECK(ticks_until_seen >= 1 && ticks_until_seen <= 25);
    end(s, &snap);
}

static void test_kernel_threads_are_left_out(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, HR_PF_KTHREAD, 0, 1, 500);
    put(126, 0, "stat",
        "126 (helper) S 2 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 7 0 0 0 0 0 0 0 0 0 0 "
        "0 0 0 0 0 0 17 2 0 0 0\n"); /* no flag, but its parent is kthreadd (2) */
    for (int i = 0; i < 3; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        CHECK(snap.n_kthreads == 2 && snap.n_procs == 0);
    }
    end(s, &snap);
}

static void test_recycled_pid_is_a_new_process(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 900, 40, 30);
    set_clock(101, 900 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    /* The PID comes back with another start time and has hardly run yet. */
    put_stat(101, 0, 0, 1, 777);
    put_counts(101, 0, 1, 2, 1);
    set_clock(101, 1 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    const proc_sample_t *p = find(&snap, 101);
    CHECK(p->detailed && p->starttime == 777);
    CHECK(p->run_ns == 1 * MS && p->vol_cs == 1); /* nothing left over from the old process */
    end(s, &snap);
}

static void test_threads_that_exit_still_count(void)
{
    snapshot_t snap = {0};
    char path[128];
    sampler_t *s = begin();
    put_stat(101, 0, 0, 3, 500);
    put_counts(101, 101, 1, 2, 2);
    put_counts(101, 102, 50, 20, 5);
    put_counts(101, 103, 70, 30, 10);
    set_clock(101, 121 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(find(&snap, 101)->run_ns == 121 * MS && find(&snap, 101)->vol_cs == 17);

    /* 103 exits, 104 starts: the total must include 103's 70 ms and never go down. */
    snprintf(path, sizeof(path), "%s/101/task/103", root);
    remove_tree(path);
    put_counts(101, 102, 60, 25, 6);
    put_counts(101, 104, 8, 3, 1);
    set_clock(101, 139 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(find(&snap, 101)->run_ns == (1 + 60 + 70 + 8) * MS);
    CHECK(find(&snap, 101)->vol_cs == 2 + 6 + 10 + 1);

    /* Only the main thread is left; it is read from /proc/101 itself now. */
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 5, 9, 9);
    set_clock(101, 143 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(find(&snap, 101)->run_ns == (5 + 60 + 70 + 8) * MS);

    /* execve() by another thread: the main TID goes on with that thread's lower counters. */
    put_counts(101, 0, 3, 1, 1);
    set_clock(101, 146 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(find(&snap, 101)->run_ns == (3 + 5 + 60 + 70 + 8) * MS);
    end(s, &snap);
}

static void test_process_that_exits(void)
{
    snapshot_t snap = {0};
    char path[128];
    sampler_t *s = begin();
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 10, 4, 3);
    put_stat(126, 0, 0, 1, 600);
    put_counts(126, 0, 10, 4, 3);
    set_clock(101, 10 * MS);
    set_clock(126, 10 * MS);
    put_stat(151, 0, 0, 1, 700); /* has no schedstat any more and no clock: exiting right now */
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 2);

    snprintf(path, sizeof(path), "%s/126", root);
    remove_tree(path);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 1 && snap.procs[0].pid == 101);
    end(s, &snap);
}

static void test_missing_proc(void)
{
    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/nonexistent", PERIOD_MS, fake_cpu_time);
    fprintf(stderr, "  (an error about /nonexistent is expected here) ");
    CHECK(sampler_sample(s, &snap) == -1);
    sampler_free(s);
    snapshot_free(&snap);
}

/* ---- the real /proc ---------------------------------------------------------------------------
 */

static void *spin(void *arg)
{
    for (volatile unsigned long i = 0;; i++)
        ;
    return arg;
}

/* Ch4: starts a process whose main thread sleeps while 4 other threads compute. */
static pid_t start_spinning_child(void)
{
    int ready[2];
    char byte = 0;
    if (pipe(ready) != 0)
        return -1;
    pid_t child = fork();
    if (child == 0) {
        for (int i = 0; i < 4; i++) {
            pthread_t t;
            if (pthread_create(&t, NULL, spin, NULL) != 0)
                _exit(1);
        }
        if (write(ready[1], &byte, 1) != 1)
            _exit(1);
        for (;;)
            pause();
    }
    close(ready[1]);
    ssize_t n = read(ready[0], &byte, 1); /* waits until all the threads exist */
    close(ready[0]);
    CHECK(n == 1);
    return child;
}

static void test_real_multithreaded_process(void)
{
    pid_t child = start_spinning_child();
    CHECK(child > 0);

    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/proc", PERIOD_MS, NULL);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    CHECK(sampler_sample(s, &snap) == 0);
    proc_sample_t first = *find(&snap, child);
    sampler_wait(&deadline, 300);
    CHECK(sampler_sample(s, &snap) == 0);
    proc_sample_t second = *find(&snap, child);
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);

    CHECK(first.pid == child && first.num_threads == 5);
    /* No exact times here: the spinning threads also delay the sampler itself. */
    CHECK(second.detailed && second.t > first.t);
    /* All threads are in the sum: it agrees with the kernel's own total for the process. (Both
     * grow while they are being read, hence the 10%.) */
    double run = (double)(second.run_ns - first.run_ns);
    double cpu = (double)(second.cpu_ns - first.cpu_ns);
    CHECK(run > 0 && run > 0.9 * cpu && run < 1.1 * cpu);
    sampler_free(s);
    snapshot_free(&snap);
}

static void test_finds_itself(void)
{
    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/proc", PERIOD_MS, NULL);
    CHECK(sampler_sample(s, &snap) == 0);
    const proc_sample_t *me = find(&snap, getpid());
    char name[16] = "";
    CHECK(prctl(PR_GET_NAME, name) == 0);
    CHECK(me->pid == getpid() && me->ppid == getppid());
    CHECK(strcmp(me->comm, name) == 0);
    CHECK(me->nice == getpriority(PRIO_PROCESS, 0));
    CHECK(me->policy == sched_getscheduler(0));
    CHECK(me->num_threads == 1 && me->state == 'R');
    CHECK(snap.n_kthreads > 0 && snap.n_cpus > 0);
    CHECK(find(&snap, 2)->pid == 0); /* kthreadd is left out */
    sampler_free(s);
    snapshot_free(&snap);
}

/* Ch5: the period must not drift, and an overrun must not cause a burst of catch-up ticks. */
static void test_wait_keeps_the_period(void)
{
    struct timespec start, deadline, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    deadline = start;
    for (int i = 0; i < 5; i++)
        CHECK(sampler_wait(&deadline, 20) == 0);
    long long planned =
        (deadline.tv_sec - start.tv_sec) * 1000000000LL + deadline.tv_nsec - start.tv_nsec;
    CHECK(planned == 100 * 1000000LL);

    deadline.tv_sec -= 10; /* as if one tick had taken 10 s */
    CHECK(sampler_wait(&deadline, 20) == 0);
    clock_gettime(CLOCK_MONOTONIC, &now);
    CHECK(now.tv_sec - deadline.tv_sec <= 1);
}

int main(void)
{
    test_captured_proc();
    test_reads_in_full_only_what_ran();
    test_everything_is_read_every_5s();
    test_kernel_threads_are_left_out();
    test_recycled_pid_is_a_new_process();
    test_threads_that_exit_still_count();
    test_process_that_exits();
    test_missing_proc();
    test_real_multithreaded_process();
    test_finds_itself();
    test_wait_keeps_the_period();
    return test_summary("test_sampler");
}
