/*
 * tests/test_classifier.c: the rules of docs/ARCHITECTURE.md section 5 with made-up processes.
 * Every test says what a process does in each period of 200 ms and checks what the classifier
 * thinks.
 */
#include <string.h>
#include <unistd.h>

#include "classifier.h"
#include "test.h"

#define PERIOD 0.2
#define BOOT_OFFSET 1000.0 /* CLOCK_BOOTTIME is ahead of CLOCK_MONOTONIC after a suspend */

/* ---- made-up processes ---- */

static config_t cfg;
static classifier_t *c;
static snapshot_t snap;
static proc_sample_t procs[64];
static double now; /* CLOCK_MONOTONIC */

static void begin(void)
{
    CHECK(config_defaults(&cfg));
    c = classifier_new(&cfg, 4000); /* the PID of the daemon */
    CHECK(c != NULL);
    memset(procs, 0, sizeof(procs));
    snap = (snapshot_t){.procs = procs, .period_ms = 200};
    now = 500;
}

static void end(void)
{
    classifier_free(c);
    config_free(&cfg);
}

/* A process that was born age seconds ago. */
static proc_sample_t *born(pid_t pid, pid_t ppid, const char *comm, double age)
{
    proc_sample_t *p = &procs[snap.n_procs++];
    *p = (proc_sample_t){.pid = pid, .ppid = ppid, .state = 'S', .num_threads = 1};
    p->starttime = (unsigned long long)((now + BOOT_OFFSET - age) * (double)sysconf(_SC_CLK_TCK));
    strncpy(p->comm, comm, sizeof(p->comm) - 1);
    p->detailed = true; /* the sampler always reads new processes in full */
    return p;
}

static void dies(pid_t pid)
{
    for (size_t i = 0; i < snap.n_procs; i++)
        if (procs[i].pid == pid)
            procs[i] = procs[--snap.n_procs];
}

/* What the process has done since the last tick. */
static void does(proc_sample_t *p, double run_ms, double wait_ms, int vol, int nonvol)
{
    p->run_ns += (unsigned long long)(run_ms * 1e6);
    p->cpu_ns += (unsigned long long)(run_ms * 1e6);
    p->wait_ns += (unsigned long long)(wait_ms * 1e6);
    p->vol_cs += (unsigned long long)vol;
    p->nonvol_cs += (unsigned long long)nonvol;
    p->detailed = true;
}

static void tick(pid_t fg)
{
    snap.t_mono = now;
    snap.t_boot = now + BOOT_OFFSET;
    for (size_t i = 0; i < snap.n_procs; i++)
        if (procs[i].detailed)
            procs[i].t = now;
    CHECK(classifier_tick(c, &snap, fg));
    for (size_t i = 0; i < snap.n_procs; i++)
        procs[i].detailed = false;
    now += PERIOD;
}

static const proc_state_t *state(pid_t pid)
{
    static const proc_state_t none;
    const proc_state_t *st = proctable_find(classifier_table(c), pid);
    return st != NULL ? st : &none;
}

static hr_class_t class_of(pid_t pid)
{
    return state(pid)->cls;
}

static bool near(double a, double b)
{
    return a - b < 1e-6 && b - a < 1e-6;
}

/* ---- tests ---- */

/* Two hogs share a CPU: each runs half the time and is preempted every 3 ms. */
static void test_hog_on_a_shared_cpu_is_batch(void)
{
    begin();
    proc_sample_t *hog = born(101, 1, "encoder", 100);
    does(hog, 50000, 50000, 5, 16000);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_UNKNOWN); /* its past says little about now */
    does(hog, 100, 100, 0, 33);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_BATCH); /* the second sample is enough for a first class */
    const proc_state_t *st = state(101);
    CHECK(near(st->cpu_share, 0.5) && near(st->run_share, 1.0) && near(st->vol_ratio, 0));
    CHECK(near(st->tau_burst_ms, 100)); /* not the 3 ms between two preemptions */
    for (int i = 0; i < 50; i++) {
        does(hog, 90 + i % 20, 100, i % 7 == 0, 30);
        tick(0);
        CHECK(class_of(101) == HR_CLASS_BATCH && !state(101)->changed);
    }
    end();
}

/*
 * The daemon has demoted a job, so it only gets 4% of a CPU. Its bursts must not look short now, or
 * it would be restored, demoted again, and so on.
 */
static void test_starved_job_stays_batch(void)
{
    begin();
    proc_sample_t *hog = born(101, 1, "encoder", 100);
    hog->state = 'R';
    tick(0);
    does(hog, 8, 120, 0, 3);
    tick(0);
    does(hog, 8, 180, 0, 3);
    tick(0);
    does(hog, 8, 180, 0, 3);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_BATCH); /* the burst goes on: 8, 16, 24 ms, ... */
    for (int i = 0; i < 100; i++) {
        does(hog, 8, 190, 0, 3);
        tick(0);
        CHECK(class_of(101) == HR_CLASS_BATCH && !state(101)->changed);
    }
    CHECK(state(101)->tau_burst_ms > 190 &&
          state(101)->tau_burst_ms <= 200); /* one period at most */
    for (int i = 0; i < 40; i++) {          /* it gets nothing at all for 8 s, but it is not idle */
        tick(0);
        CHECK(class_of(101) == HR_CLASS_BATCH);
    }
    /* Then it really changes: a few samples are enough. */
    hog->state = 'S';
    int ticks = 0;
    for (; class_of(101) != HR_CLASS_INTERACTIVE && ticks < 50; ticks++) {
        does(hog, 20, 5, 20, 1);
        tick(0);
    }
    CHECK(ticks <= 3);
    end();
}

static void test_exponential_average(void)
{
    begin();
    proc_sample_t *p = born(101, 1, "app", 100);
    tick(0);
    does(p, 20, 0, 4, 0); /* 4 bursts of 5 ms */
    tick(0);
    CHECK(near(state(101)->tau_burst_ms, 5)); /* starts at the first burst */
    does(p, 30, 0, 2, 0);                     /* 2 bursts of 15 ms */
    tick(0);
    CHECK(near(state(101)->tau_burst_ms, 0.5 * 15 + 0.5 * 5));
    does(p, 2, 0, 1, 0);
    tick(0);
    CHECK(near(state(101)->tau_burst_ms, 0.5 * 2 + 0.5 * 10));
    tick(0); /* has not run: nothing to learn */
    CHECK(near(state(101)->tau_burst_ms, 6));
    end();
}

/* Sleeps 95% of the time: many short bursts, like an editor or a music player. */
static void test_interactive(void)
{
    begin();
    proc_sample_t *p = born(101, 1, "player", 100);
    tick(0);
    for (int i = 0; i < 50; i++) {
        does(p, 10, i % 10 == 0 ? 60 : 2, 20, 1); /* sometimes it waits long for a CPU */
        tick(0);
        CHECK(class_of(101) == HR_CLASS_INTERACTIVE);
    }
    /* Wants more than 60% of a CPU, but in bursts of 2 ms between voluntary waits. */
    for (int i = 0; i < 10; i++) {
        does(p, 120, 60, 60, 10);
        tick(0);
        CHECK(class_of(101) == HR_CLASS_INTERACTIVE);
    }
    end();
}

static void test_io_bound(void)
{
    begin();
    proc_sample_t *p = born(101, 1, "backup", 100);
    tick(0);
    for (int i = 0; i < 12; i++) {
        does(p, 10, 2, 30, 0);
        p->state = i % 2 == 0 ? 'D' : 'S'; /* half of the samples find it waiting for the disk */
        tick(0);
    }
    CHECK(class_of(101) == HR_CLASS_IO_BOUND);
    CHECK(near(state(101)->d_state_share, 0.5));
    end();
}

static void test_idle_after_5s(void)
{
    begin();
    proc_sample_t *p = born(101, 1, "clock", 100), *q = born(102, 1, "sleeper", 100);
    tick(0);
    does(p, 10, 0, 5, 0);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_INTERACTIVE);
    int ticks = 0;
    for (; class_of(101) != HR_CLASS_IDLE && ticks < 100; ticks++) {
        if (ticks % 4 == 0) /* half a percent of a CPU */
            does(p, 4, 0, 1, 0);
        tick(0);
    }
    CHECK(ticks >= 25 && ticks <= 30);     /* 5 s, and 3 samples to confirm the change */
    CHECK(class_of(102) == HR_CLASS_IDLE); /* never ran at all */
    /* It wakes up and works: no class sticks for ever. */
    for (int i = 0; i < 3; i++) {
        CHECK(class_of(101) == HR_CLASS_IDLE);
        does(p, 20, 0, 10, 0);
        tick(0);
    }
    CHECK(class_of(101) == HR_CLASS_INTERACTIVE);
    (void)q;
    end();
}

/* Born while the daemon runs: the first reading is already a window of data. */
static void test_newborn_is_labelled_at_once(void)
{
    begin();
    born(50, 1, "old", 100);
    tick(0);
    proc_sample_t *hog = born(101, 50, "cc1", 0.15), *app = born(102, 50, "editor", 0.15);
    does(hog, 80, 60, 1, 20);
    does(app, 30, 5, 15, 1);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_BATCH && class_of(102) == HR_CLASS_INTERACTIVE);
    CHECK(near(state(101)->run_share, 140 / 150.0));

    /* Found while still in its first CPU burst: too early to tell. */
    proc_sample_t *early = born(103, 50, "cc1", 0.005);
    does(early, 4, 0, 0, 1);
    tick(0);
    CHECK(class_of(103) == HR_CLASS_UNKNOWN);
    does(early, 110, 80, 0, 30);
    tick(0);
    CHECK(class_of(103) == HR_CLASS_BATCH);
    end();
}

static void test_flapping_changes_nothing(void)
{
    begin();
    proc_sample_t *p = born(101, 1, "app", 100);
    tick(0);
    does(p, 10, 2, 20, 1);
    tick(0);
    CHECK(class_of(101) == HR_CLASS_INTERACTIVE);
    for (int i = 0; i < 40; i++) {
        if (i % 3 < 2)
            does(p, 190, 10, 0, 40); /* two samples as BATCH ... */
        else
            does(p, 10, 2, 50, 1); /* ... and one as INTERACTIVE */
        tick(0);
        CHECK(class_of(101) == HR_CLASS_INTERACTIVE && !state(101)->changed);
    }
    int ticks = 0;
    for (; class_of(101) != HR_CLASS_BATCH && ticks < 20; ticks++) {
        does(p, 190, 10, 0, 40);
        tick(0);
    }
    CHECK(ticks <= 3 && state(101)->changed);
    end();
}

/* Runs a compiler under parent that lives for one tick. */
static void compile_one(pid_t pid, pid_t parent)
{
    proc_sample_t *p = born(pid, parent, "cc1", 0.15);
    does(p, 90, 40, 1, 20);
    tick(0);
    dies(pid);
}

static void test_spawner(void)
{
    begin();
    born(20, 1, "bash", 100);
    born(30, 20, "make", 100);
    born(31, 30, "sh", 100);
    tick(0);
    compile_one(101, 31);
    compile_one(102, 31);
    CHECK(!state(30)->spawner && !state(31)->spawner);
    compile_one(103, 31);
    CHECK(state(31)->spawner && state(30)->spawner); /* the whole chain up to the shell */
    CHECK(class_effective(state(30)) == HR_CLASS_BATCH && class_of(30) != HR_CLASS_BATCH);
    CHECK(!state(20)->spawner && state(20)->n_credits == 0); /* bash is in spawner_never */
    CHECK(class_effective(state(20)) != HR_CLASS_BATCH);

    /* A helper of make that only waits for the compiler belongs to the job, too. */
    proc_sample_t *gcc = born(105, 31, "gcc", 0.1);
    does(gcc, 3, 1, 4, 0);
    tick(0);
    CHECK(class_of(105) == HR_CLASS_INTERACTIVE && class_effective(state(105)) == HR_CLASS_BATCH);
    born(106, 20, "top", 100); /* started from the same shell, but not by make */
    tick(0);
    CHECK(!state(106)->of_spawner);

    /* 5 s without another compiler: make is an ordinary process again. */
    int ticks = 2;
    for (; state(30)->spawner && ticks < 100; ticks++)
        tick(0);
    CHECK(ticks >= 25 && ticks <= 27);
    CHECK(!state(105)->of_spawner && class_effective(state(105)) == HR_CLASS_INTERACTIVE);

    /* Three jobs at once, and one of them takes 20 s: make stays a spawner for that long. */
    compile_one(107, 31);
    compile_one(108, 31);
    proc_sample_t *big = born(109, 31, "cc1", 0.15);
    for (int i = 0; i < 100; i++) {
        does(big, 90, 100, 0, 20);
        tick(0);
        CHECK(state(30)->spawner && state(31)->spawner && state(105)->of_spawner);
    }
    dies(109);
    for (ticks = 0; state(30)->spawner && ticks < 100; ticks++)
        tick(0);
    CHECK(ticks >= 25 && ticks <= 27);

    /* Three jobs, but too far apart. */
    for (int i = 0; i < 3; i++) {
        compile_one(110 + i, 31);
        for (int k = 0; k < 14; k++)
            tick(0);
    }
    CHECK(!state(30)->spawner);
    end();
}

static void test_spawner_stops_at_protected_processes(void)
{
    begin();
    born(1, 0, "systemd", 1000);
    born(20, 1, "Xorg", 100); /* on the deny list */
    born(30, 20, "launcher", 100);
    born(40, 1, "ide", 100);
    born(41, 40, "indexer", 100);
    tick(40);
    for (int i = 0; i < 4; i++) {
        proc_sample_t *a = born(200 + i, 30, "job", 0.1);
        does(a, 90, 5, 0, 20);
        proc_sample_t *b = born(300 + i, 41, "job", 0.1);
        does(b, 90, 5, 0, 20);
        tick(40);
    }
    CHECK(state(30)->spawner);
    CHECK(state(20)->denied && state(20)->n_credits == 0 && state(1)->n_credits == 0);
    CHECK(state(41)->is_fg && !state(41)->spawner && !state(40)->spawner); /* the active window */
    end();
}

static void test_foreground(void)
{
    begin();
    born(10, 1, "browser", 100);
    born(11, 10, "zygote", 100);
    proc_sample_t *page = born(12, 11, "page", 100);
    born(20, 1, "xfce4-terminal", 100);
    born(21, 20, "bash", 100);
    born(22, 21, "make", 100);
    proc_sample_t *job = born(23, 22, "cc1", 100);
    tick(10);
    for (int i = 0; i < 5; i++) {
        does(page, 190, 5, 0, 10); /* both compute all the time */
        does(job, 190, 5, 0, 10);
        tick(10);
    }
    CHECK(state(10)->is_fg && state(11)->is_fg && state(12)->is_fg); /* the app and its helpers */
    CHECK(class_of(12) == HR_CLASS_BATCH && class_effective(state(12)) == HR_CLASS_INTERACTIVE);
    CHECK(!state(20)->is_fg && class_effective(state(23)) == HR_CLASS_BATCH);

    tick(20); /* the user clicks on the terminal */
    CHECK(state(20)->is_fg && !state(21)->is_fg && !state(22)->is_fg && !state(23)->is_fg);
    CHECK(class_effective(state(23)) == HR_CLASS_BATCH); /* the compiler is still background work */
    CHECK(!state(10)->is_fg && class_effective(state(12)) == HR_CLASS_BATCH);

    tick(0); /* no active window known */
    CHECK(!state(20)->is_fg && !state(10)->is_fg);
    end();
}

static void test_protected_processes(void)
{
    begin();
    born(1, 0, "systemd", 1000);
    born(20, 1, "xfce4-terminal", 100);
    born(21, 20, "zsh", 100);
    born(22, 21, "sudo", 100);
    born(4000, 22, "headroomd", 1);
    proc_sample_t *app = born(30, 21, "vim", 100);
    born(40, 1, "pipewire-pulse", 100);
    tick(0);
    CHECK(state(1)->denied && state(4000)->denied); /* PID 1 and the daemon itself */
    CHECK(state(22)->denied && state(21)->denied && state(20)->denied); /* what started it */
    CHECK(state(40)->denied && !state(30)->denied);

    strcpy(app->comm, "Xorg"); /* execve() */
    app->detailed = true;
    tick(0);
    CHECK(state(30)->denied);
    strcpy(procs[2].comm, "renamed"); /* still the shell that started the daemon */
    procs[2].detailed = true;
    tick(0);
    CHECK(state(21)->denied);
    end();
}

/* Phase 5: if the classifier is too slow, snapshots are dropped, also those with full readings. */
static void test_dropped_snapshots(void)
{
    begin();
    proc_sample_t *hog = born(101, 1, "encoder", 100), *quiet = born(102, 1, "new", 100);
    hog->t = quiet->t = now - PERIOD;        /* read in a snapshot that never arrived */
    hog->detailed = quiet->detailed = false; /* now they come as "nothing new" */
    tick(0);
    CHECK(strcmp(state(101)->last.comm, "encoder") == 0 && near(state(101)->last.t, 499.8));
    does(hog, 200, 200, 0, 60); /* in 0.4 s */
    hog->t = now;
    hog->detailed = false; /* this reading was in a dropped snapshot as well */
    now += PERIOD;
    tick(0);
    CHECK(class_of(101) == HR_CLASS_BATCH && near(state(101)->run_share, 1));
    end();
}

int main(void)
{
    test_hog_on_a_shared_cpu_is_batch();
    test_starved_job_stays_batch();
    test_exponential_average();
    test_interactive();
    test_io_bound();
    test_idle_after_5s();
    test_newborn_is_labelled_at_once();
    test_flapping_changes_nothing();
    test_spawner();
    test_spawner_stops_at_protected_processes();
    test_foreground();
    test_protected_processes();
    test_dropped_snapshots();
    return test_summary("test_classifier");
}
