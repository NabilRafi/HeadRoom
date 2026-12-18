/*
 * tests/test_sampler.c: the sampler against a /proc tree and a CPU clock that the test controls (so
 * that PIDs can be recycled and threads can exit exactly when we want), and then against the real
 * /proc with a real multithreaded process. Run from the top of the repository.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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

#define PERIOD_MS 200 /* a full reading is due every 50 ticks, when (tick + pid) % 50 == 0 */
#define MS 1000000ULL

/* ---- a fake /proc and a fake CPU clock --------------------------------------------------------
 */

static char root[64];
static struct {
    pid_t pid;
    unsigned long long ns;
} clocks[16];
static int clock_readings;

static void set_clock(pid_t pid, unsigned long long ns)
{
    for (size_t i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++)
        if (clocks[i].pid == pid || clocks[i].pid == 0) {
            clocks[i].pid = pid;
            clocks[i].ns = ns;
            return;
        }
}

/* The process is gone: asking for its clock fails from now on. */
static void drop_clock(pid_t pid)
{
    for (size_t i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++)
        if (clocks[i].pid == pid)
            clocks[i].pid = -1;
}

static int fake_cpu_time(pid_t pid, clockid_t *clk, unsigned long long *ns)
{
    (void)clk;
    clock_readings++;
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

static void put_system_file(const char *name, const char *text)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL && fputs(text, f) >= 0 && fclose(f) == 0);
}

/* What the kernel says in /proc/loadavg about the PID that it has handed out last. */
static void set_last_pid(int pid)
{
    char text[64];
    snprintf(text, sizeof(text), "0.17 0.30 0.63 1/405 %d\n", pid);
    put_system_file("loadavg", text);
}

/*
 * Writes root/<pid>/<name>, or root/<pid>/task/<tid>/<name> if tid is another thread. If tid is the
 * main thread, its directory under task is created as well, so that it is listed there.
 */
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
    if (tid == pid)
        snprintf(path, sizeof(path), "%s/%d", root, pid);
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
    put_system_file("stat", "cpu  1 0 1 8 0 0 0 0 0 0\ncpu0 1 0 1 8 0 0 0 0 0 0\nintr 0\n");
    set_last_pid(1000);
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

static void test_everything_is_read_every_10s(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, 0, 0, 1, 500);
    put_counts(101, 0, 10, 4, 3);
    set_clock(101, 10 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    put_stat(101, 0, 5, 1, 500); /* somebody calls renice on a sleeping process */
    int full = 0, ticks_until_seen = 0;
    for (int i = 1; i <= 100; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        full += find(&snap, 101)->detailed;
        if (ticks_until_seen == 0 && find(&snap, 101)->nice == 5)
            ticks_until_seen = i;
    }
    CHECK(full == 2); /* 100 ticks = 20 s */
    CHECK(ticks_until_seen >= 1 && ticks_until_seen <= 50);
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
    drop_clock(126);
    for (int i = 0; i < 3; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        CHECK(snap.n_procs == 1 && snap.procs[0].pid == 101);
    }
    end(s, &snap);
}

static void put_process(pid_t pid, int starttime)
{
    put_stat(pid, 0, 0, 1, starttime);
    put_counts(pid, 0, 10, 4, 3);
    set_clock(pid, 10 * MS);
}

static void test_new_process_is_found_without_listing(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_process(101, 500);
    for (int i = 0; i < 3; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 1);

    put_process(1003, 900); /* the kernel hands out 1001 to 1005, and 1003 is a process */
    set_last_pid(1005);
    put_process(900,
                900); /* in /proc, but not among the new PIDs: shows that /proc is not listed */
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 2 && snap.procs[1].pid == 1003 && snap.procs[1].detailed);

    /* A fork() in progress: PID 1006 has been handed out, the process appears a little later. */
    set_last_pid(1006);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 2);
    put_process(1006, 901);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 3 && snap.procs[2].pid == 1006);

    /* /proc is still listed every 10 s, so nothing can stay hidden for longer than that. */
    for (int i = 6; i <= 50; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 4 && find(&snap, 900)->pid == 900);
    end(s, &snap);
}

static void test_many_new_processes(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    for (int i = 0; i < 3; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    put_process(5000, 900);
    set_last_pid(9000); /* too many to try one by one */
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs == 1 && snap.procs[0].pid == 5000);
    end(s, &snap);
}

/* The kernel reaches pid_max and starts again from the bottom: old PIDs get new owners. */
static void test_pid_counter_starts_again(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_stat(101, HR_PF_KTHREAD, 0, 1, 500);
    for (int i = 0; i < 3; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_kthreads == 1 && snap.n_procs == 0);
    put_process(101, 900); /* the kernel thread has exited, a program has its PID now */
    set_last_pid(150);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_kthreads == 0 && snap.n_procs == 1 && snap.procs[0].starttime == 900);
    end(s, &snap);
}

static void test_missing_proc(void)
{
    fprintf(stderr, "  (an error about /nonexistent is expected here) ");
    CHECK(sampler_new("/nonexistent", PERIOD_MS, fake_cpu_time) == NULL);
    CHECK(fcntl(STDIN_FILENO, F_GETFD) != -1); /* the failure path closes only its own files */
}

/* How many files does this test program have open? */
static int open_files(void)
{
    int n = 0;
    DIR *dir = opendir("/proc/self/fd");
    CHECK(dir != NULL);
    while (dir != NULL && readdir(dir) != NULL)
        n++;
    if (dir != NULL)
        closedir(dir);
    return n;
}

/* A process that runs on every tick is read through files that stay open, others are not. */
static void test_files_of_busy_processes_stay_open(void)
{
    snapshot_t snap = {0};
    int at_start = open_files();
    sampler_t *s = begin();
    int idle = open_files();
    put_process(101, 500);
    for (int i = 1; i <= 6; i++) {
        put_counts(101, 0, 10 + 10ULL * i, 4 + i, 3);
        set_clock(101, (10 + 10ULL * i) * MS);
        CHECK(sampler_sample(s, &snap) == 0);
        CHECK(snap.n_detailed == 1 && find(&snap, 101)->run_ns == (10 + 10ULL * i) * MS);
        CHECK(open_files() == idle + (i > 2 ? 3 : 0)); /* stat, schedstat and status */
    }
    CHECK(sampler_sample(s, &snap) == 0); /* it has not run since */
    CHECK(snap.n_detailed == 0 && open_files() == idle);

    for (int i = 7; i <= 10; i++) {
        put_counts(101, 0, 10 + 10ULL * i, 4 + i, 3);
        set_clock(101, (10 + 10ULL * i) * MS);
        CHECK(sampler_sample(s, &snap) == 0);
    }
    CHECK(open_files() == idle + 3);
    end(s, &snap); /* closes them too */
    CHECK(open_files() == at_start);
}

/* A process that has been busy for a while is read on every second tick, as long as it is busy. */
static void test_steady_process(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    int idle = open_files(), full = 0;
    unsigned long long ms = 10;
    put_process(101, 500);
    for (int i = 1; i <= 40; i++) {
        bool was_detailed = find(&snap, 101)->detailed;
        ms += 10;
        put_counts(101, 0, ms, 4 + i, 3);
        set_clock(101, ms * MS);
        CHECK(sampler_sample(s, &snap) == 0);
        const proc_sample_t *p = find(&snap, 101);
        CHECK(p->cpu_ns == ms * MS); /* the clock is read on every tick */
        CHECK(p->detailed ? p->run_ns == ms * MS : p->run_ns == (ms - 10) * MS);
        CHECK(p->detailed || was_detailed); /* never two ticks in a row without a reading */
        full += i > 20 && p->detailed;
        CHECK(i <= 10 ? p->detailed : open_files() == idle + 3);
    }
    CHECK(full == 10);

    drop_clock(101); /* it exits: that is noticed at once, also on a tick without a reading */
    char path[128];
    snprintf(path, sizeof(path), "%s/101", root);
    remove_tree(path);
    CHECK(sampler_sample(s, &snap) == 0 && snap.n_procs == 0);

    put_process(1001, 900); /* this one stops running: from then on it is a quiet process */
    set_last_pid(1001);
    for (int i = 1; i <= 20; i++) {
        set_clock(1001, (10 + 10ULL * (unsigned)i) * MS);
        CHECK(sampler_sample(s, &snap) == 0);
    }
    for (int i = 0; i < 3; i++) /* what it did last, perhaps a rest, and nothing new */
        CHECK(sampler_sample(s, &snap) == 0);
    CHECK(open_files() == idle && !find(&snap, 1001)->detailed);
    end(s, &snap);
}

/* Only users want to see the load of the CPUs, so it is read when they do. */
static void test_sleeping_process(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_process(101, 500);
    set_clock(101, 10 * MS);
    for (int i = 0; i < 20; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    clock_readings = 0;
    for (int i = 0; i < 20; i++)
        CHECK(sampler_sample(s, &snap) == 0 && snap.n_procs == 1);
    CHECK(clock_readings == 10); /* now it is only asked on every second tick */

    set_clock(101, 60 * MS); /* it wakes up: two ticks are enough to notice that ... */
    bool noticed = false;
    for (int i = 0; i < 2; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        noticed = noticed || find(&snap, 101)->detailed;
    }
    CHECK(noticed);
    for (int i = 0; i < 5; i++) { /* ... and from then on every tick counts again */
        set_clock(101, (70 + 10ULL * (unsigned)i) * MS);
        CHECK(sampler_sample(s, &snap) == 0 && find(&snap, 101)->detailed);
    }

    for (int i = 0; i < 20; i++)
        CHECK(sampler_sample(s, &snap) == 0);
    drop_clock(101); /* it exits in its sleep */
    char path[128];
    snprintf(path, sizeof(path), "%s/101", root);
    remove_tree(path);
    CHECK(sampler_sample(s, &snap) == 0 && sampler_sample(s, &snap) == 0 && snap.n_procs == 0);
    end(s, &snap);
}

static void test_load_on_request(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    int with_load = 0;
    CHECK(sampler_sample(s, &snap) == 0 && snap.n_cpus == 1 && snap.period_ms == PERIOD_MS);
    sampler_load_every(s, 5);
    for (int i = 0; i < 20; i++)
        with_load += sampler_sample(s, &snap) == 0 && snap.n_cpus == 1;
    CHECK(with_load == 4);
    sampler_load_every(s, 0);
    for (int i = 0; i < 20; i++)
        CHECK(sampler_sample(s, &snap) == 0 && snap.n_cpus == 0 && snap.psi_cpu_avg10 == -1);
    end(s, &snap);
}

static void test_other_period(void)
{
    snapshot_t snap = {0};
    sampler_t *s = begin();
    put_process(101, 500);
    CHECK(sampler_sample(s, &snap) == 0);
    sampler_set_period(s, 1000); /* so 1% of the period is 10 ms now */
    put_counts(101, 0, 19, 5, 3);
    set_clock(101, 19 * MS);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.period_ms == 1000 && !find(&snap, 101)->detailed);
    put_counts(101, 0, 20, 6, 3);
    set_clock(101, 20 * MS);
    CHECK(sampler_sample(s, &snap) == 0 && find(&snap, 101)->detailed);
    end(s, &snap);
}

/* The number of open files is limited: too many busy processes must not stop the sampler. */
static void test_limit_on_open_files(void)
{
    snapshot_t snap = {0};
    struct rlimit before, low;
    CHECK(getrlimit(RLIMIT_NOFILE, &before) == 0);
    low = before;
    low.rlim_cur = 32; /* the sampler keeps at most half of that open */
    CHECK(setrlimit(RLIMIT_NOFILE, &low) == 0);
    sampler_t *s = begin();
    int idle = open_files();
    for (int i = 1; i <= 5; i++) {
        for (pid_t pid = 101; pid <= 112; pid++) { /* 12 processes have 36 files */
            put_stat(pid, 0, 0, 1, 500);
            put_counts(pid, 0, 10ULL * i, 4 + i, 3);
            set_clock(pid, 10ULL * i * MS);
        }
        CHECK(sampler_sample(s, &snap) == 0);
        CHECK(snap.n_procs == 12 && snap.n_detailed == 12);
        for (pid_t pid = 101; pid <= 112; pid++)
            CHECK(find(&snap, pid)->run_ns == 10ULL * i * MS);
        CHECK(open_files() <= idle + 16);
    }
    CHECK(open_files() > idle);
    end(s, &snap);
    CHECK(setrlimit(RLIMIT_NOFILE, &before) == 0);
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

/* Counts the processes in a snapshot that are really threads of this process. */
static int threads_reported(const snapshot_t *snap, pid_t pid)
{
    char path[64];
    int n = 0;
    snprintf(path, sizeof(path), "/proc/%d/task", pid);
    DIR *dir = opendir(path);
    CHECK(dir != NULL);
    for (struct dirent *d = dir ? readdir(dir) : NULL; d != NULL; d = readdir(dir)) {
        pid_t tid = atoi(d->d_name);
        n += tid > 0 && tid != pid && find(snap, tid)->pid == tid;
    }
    if (dir != NULL)
        closedir(dir);
    return n;
}

static void test_real_multithreaded_process(void)
{
    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/proc", PERIOD_MS, NULL);
    for (int i = 0; i < 3; i++)
        CHECK(sampler_sample(s, &snap) == 0);

    /* Started after the sampler, so it is found by its new PID; its threads have new PIDs too, but
     * must not be taken for processes. */
    pid_t child = start_spinning_child();
    CHECK(child > 0);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    CHECK(sampler_sample(s, &snap) == 0);
    proc_sample_t before = *find(&snap, child);
    CHECK(threads_reported(&snap, child) == 0);
    CHECK(before.pid == child && before.num_threads == 5);
    /*
     * All threads are in the sum: it agrees with the kernel's own total for the process. Both grow
     * while they are being read, hence the 10%. A host that stops the virtual machine between the
     * reads makes them differ more, so up to three tries; a thread that is left out (a fifth of the
     * sum) would spoil every one of them.
     */
    bool agrees = false;
    for (int try = 0; try < 3 && !agrees; try++) {
        sampler_wait(&deadline, 300);
        CHECK(sampler_sample(s, &snap) == 0);
        proc_sample_t after = *find(&snap, child);
        /* No exact times here: the spinning threads also delay the sampler itself. */
        CHECK(after.detailed && after.t > before.t);
        double run = (double)(after.run_ns - before.run_ns);
        double cpu = (double)(after.cpu_ns - before.cpu_ns);
        agrees = run > 0 && run > 0.9 * cpu && run < 1.1 * cpu;
        before = after;
    }
    CHECK(agrees);
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    sampler_free(s);
    snapshot_free(&snap);
}

/* A file that stays open belongs to the process, not to the PID: reading it fails after the exit.
 */
static void test_real_busy_process_exits(void)
{
    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/proc", PERIOD_MS, NULL);
    CHECK(sampler_sample(s, &snap) == 0);
    int idle = open_files();
    pid_t child = start_spinning_child();
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    unsigned long long last = 0;
    for (int i = 0; i < 5; i++) {
        CHECK(sampler_sample(s, &snap) == 0);
        CHECK(find(&snap, child)->detailed && find(&snap, child)->run_ns > last);
        last = find(&snap, child)->run_ns;
        sampler_wait(&deadline, 50);
    }
    CHECK(open_files() > idle);
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    CHECK(sampler_sample(s, &snap) == 0);
    CHECK(snap.n_procs > 0 && find(&snap, child)->pid == 0);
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
    test_everything_is_read_every_10s();
    test_kernel_threads_are_left_out();
    test_recycled_pid_is_a_new_process();
    test_threads_that_exit_still_count();
    test_process_that_exits();
    test_new_process_is_found_without_listing();
    test_many_new_processes();
    test_pid_counter_starts_again();
    test_files_of_busy_processes_stay_open();
    test_steady_process();
    test_sleeping_process();
    test_load_on_request();
    test_other_period();
    test_limit_on_open_files();
    test_missing_proc();
    test_real_multithreaded_process();
    test_real_busy_process_exits();
    test_finds_itself();
    test_wait_keeps_the_period();
    return test_summary("test_sampler");
}
