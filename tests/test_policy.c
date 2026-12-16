/*
 * tests/test_policy.c: the policy engine on real child processes. After every step the test asks
 * the kernel which settings each thread has. Runs as a normal user and as root; a normal user may
 * not lower nice values again, so then those stay (docs/ARCHITECTURE.md section 7).
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "change.h"
#include "policy.h"
#include "procread.h"
#include "schedctl.h"
#include "statefile.h"
#include "test.h"

#define THREADS 3

static config_t cfg;
static proctable_t *table;
static policy_t *policy;
static proc_sample_t procs[16];
static snapshot_t snap;
static bool root;

/* ---- child processes ---- */

typedef struct {
    pid_t pid, tid[THREADS];
    int fd; /* 'f' sent here makes the child fork, 'x' ends its main thread */
} child_t;

static int to_parent;

static void *sleeping_thread(void *nice)
{
    pid_t tid = (pid_t)syscall(SYS_gettid);
    if (nice != NULL)
        setpriority(PRIO_PROCESS, (id_t)tid, *(int *)nice);
    if (write(to_parent, &tid, sizeof(tid)) != sizeof(tid))
        _exit(1);
    for (;;)
        pause();
}

static void run_child(int commands)
{
    static int own_nice = 5;
    pthread_t thread;
    char byte;
    pid_t tid = getpid();
    if (write(to_parent, &tid, sizeof(tid)) != sizeof(tid) ||
        pthread_create(&thread, NULL, sleeping_thread, NULL) != 0)
        _exit(1);
    usleep(20000); /* so that the threads report in this order */
    if (pthread_create(&thread, NULL, sleeping_thread, &own_nice) != 0)
        _exit(1);
    while (read(commands, &byte, 1) == 1) {
        if (byte == 'x')
            pthread_exit(NULL); /* ends only this thread; the process lives on without it */
        pid_t pid = fork();
        if (pid == 0)
            for (;;)
                pause();
        if (write(to_parent, &pid, sizeof(pid)) != sizeof(pid))
            _exit(1);
    }
    _exit(0);
}

static int from_child;

/* Starts a process with 3 threads, of which the last one has the nice value 5. */
static child_t start_child(void)
{
    child_t c;
    int up[2], down[2];
    CHECK(pipe(up) == 0 && pipe(down) == 0);
    c.pid = fork();
    if (c.pid == 0) {
        close(up[0]);
        close(down[1]);
        to_parent = up[1];
        run_child(down[0]);
    }
    close(up[1]);
    close(down[0]);
    from_child = up[0];
    c.fd = down[1];
    for (int i = 0; i < THREADS; i++)
        CHECK(read(from_child, &c.tid[i], sizeof(pid_t)) == sizeof(pid_t));
    return c;
}

static pid_t make_it_fork(const child_t *c)
{
    pid_t pid = 0;
    CHECK(write(c->fd, "f", 1) == 1 && read(from_child, &pid, sizeof(pid)) == sizeof(pid));
    return pid;
}

static void stop_child(const child_t *c)
{
    kill(c->pid, SIGKILL);
    waitpid(c->pid, NULL, 0);
    close(c->fd);
    close(from_child);
}

static bool has(pid_t tid, int nice, int policy_wanted)
{
    sched_settings_t s;
    if (schedctl_get(tid, &s) != 0)
        return false;
    if (s.nice != nice || s.policy != policy_wanted)
        fprintf(stderr, "  %d has nice %d and policy %d\n", (int)tid, s.nice, s.policy);
    return s.nice == nice && s.policy == policy_wanted;
}

/* After a change has been taken back: a normal user cannot get the nice value down again. */
static bool restored(pid_t tid, int nice, int while_changed)
{
    return has(tid, root ? nice : while_changed, SCHED_OTHER);
}

/* ---- the engine ---- */

static void begin(const policy_options_t *opt)
{
    table = proctable_new();
    policy = policy_new(&cfg, opt, table);
    CHECK(policy != NULL);
    snap = (snapshot_t){.procs = procs};
}

static void end(void)
{
    policy_free(policy);
    proctable_free(table);
}

/* A snapshot of these processes, which must be in the order of their PIDs. 0 ends the list. */
static void see(const pid_t *pids)
{
    bool is_new;
    proctable_begin(table);
    for (snap.n_procs = 0; pids[snap.n_procs] != 0; snap.n_procs++) {
        proc_sample_t *p = &procs[snap.n_procs];
        CHECK(procread_stat(pids[snap.n_procs], p));
        proc_state_t *st = proctable_see(table, p->pid, p->starttime, &is_new);
        st->last = *p;
        st->fresh = is_new;
    }
    proctable_end(table);
    snap.t_mono += 0.2;
}

static proc_state_t *state(pid_t pid)
{
    return proctable_find(table, pid);
}

static void test_demote_and_restore(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    CHECK(policy_tick(policy, &snap, 0, true));
    CHECK(policy_changed(policy) == 0 && has(c.pid, 0, SCHED_OTHER)); /* no class yet */

    state(c.pid)->cls = HR_CLASS_BATCH;
    unsigned long before = schedctl_count();
    CHECK(policy_tick(policy, &snap, 0, true) && policy_changed(policy) == 1);
    CHECK(schedctl_count() - before == THREADS); /* one system call for each thread */
    CHECK(has(c.tid[0], 10, SCHED_BATCH) && has(c.tid[1], 10, SCHED_BATCH));
    CHECK(has(c.tid[2], 15, SCHED_BATCH)); /* the threads keep their order */

    for (int i = 0; i < 10; i++)
        CHECK(policy_tick(policy, &snap, 0, true));
    CHECK(schedctl_count() - before == THREADS); /* nothing to do, so no more system calls */

    state(c.pid)->cls = HR_CLASS_IDLE; /* only a label: idle processes have their own settings */
    CHECK(policy_tick(policy, &snap, 0, true) && policy_changed(policy) == 0);
    CHECK(restored(c.tid[0], 0, 10) && restored(c.tid[1], 0, 10) && restored(c.tid[2], 5, 15));
    for (int i = 0; i < 10; i++)
        policy_tick(policy, &snap, 0, true);
    CHECK(state(c.pid)->change == NULL); /* the record is not kept for ever */
    end();
    stop_child(&c);
}

static void test_switched_off(void)
{
    child_t a = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){a.pid, 0});
    state(a.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(has(a.pid, 10, SCHED_BATCH));
    CHECK(policy_tick(policy, &snap, 0, false) && policy_changed(policy) == 0);
    CHECK(restored(a.pid, 0, 10));
    CHECK(policy_tick(policy, &snap, 0, true) && policy_changed(policy) == 1); /* and on again */
    policy_tick(policy, &snap, 0, false);
    end();
    stop_child(&a);
}

/* Ch3: fork() copies the settings, so a child of a changed process has to be restored, too. */
static void test_children_inherit(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    pid_t kid = make_it_fork(&c);
    CHECK(has(kid, 10, SCHED_BATCH));

    see((pid_t[]){c.pid, kid, 0});
    unsigned long before = schedctl_count();
    CHECK(policy_tick(policy, &snap, 0, true) && policy_changed(policy) == 2);
    CHECK(schedctl_count() == before); /* it is a batch job until its own class is known */
    state(kid)->fresh = false;
    state(kid)->cls = HR_CLASS_INTERACTIVE;
    policy_tick(policy, &snap, 0, true);
    CHECK(restored(kid, 0, 10) && has(c.pid, 10, SCHED_BATCH));

    /* Forked before the parent was restored, seen only after that. */
    pid_t late = make_it_fork(&c);
    policy_tick(policy, &snap, 0, false);
    see((pid_t[]){c.pid, kid, late, 0});
    policy_tick(policy, &snap, 0, false);
    CHECK(restored(late, 0, 10) && policy_changed(policy) == 0);

    /* Forked afterwards: nothing to do. As a user, it has inherited what could not be restored. */
    pid_t later = make_it_fork(&c);
    see((pid_t[]){c.pid, kid, late, later, 0});
    before = schedctl_count();
    policy_tick(policy, &snap, 0, false);
    CHECK(schedctl_count() == before && restored(later, 0, 10));
    end();
    kill(kid, SIGKILL);
    kill(late, SIGKILL);
    kill(later, SIGKILL);
    stop_child(&c);
}

static void test_protected_processes(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    unsigned long before = schedctl_count();
    state(c.pid)->cls = HR_CLASS_BATCH;
    state(c.pid)->denied = true;
    policy_tick(policy, &snap, 0, true);
    CHECK(schedctl_count() == before && state(c.pid)->change == NULL);

    /* Its owner has put it below everything else already. */
    struct sched_param none = {0};
    state(c.pid)->denied = false;
    for (int i = 0; i < THREADS; i++)
        CHECK(sched_setscheduler(c.tid[i], SCHED_IDLE, &none) == 0);
    policy_tick(policy, &snap, 0, true);
    CHECK(schedctl_count() == before && has(c.pid, 0, SCHED_IDLE));
    policy_tick(policy, &snap, 0, false);
    CHECK(schedctl_count() == before && has(c.pid, 0, SCHED_IDLE));
    end();
    stop_child(&c);
}

/* What the user or the program has changed in the meantime is not ours to take back. */
static void test_the_user_has_the_last_word(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(setpriority(PRIO_PROCESS, (id_t)c.pid, 12) == 0);
    policy_tick(policy, &snap, 0, true);
    CHECK(has(c.pid, 12, SCHED_BATCH));
    policy_tick(policy, &snap, 0, false);
    CHECK(has(c.pid, 12, SCHED_OTHER));
    end();
    stop_child(&c);
}

static void test_dry_run(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){.dry_run = true});
    see((pid_t[]){c.pid, 0});
    unsigned long before = schedctl_count();
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    policy_tick(policy, &snap, 0, false);
    CHECK(schedctl_count() == before);
    CHECK(has(c.tid[0], 0, SCHED_OTHER) && has(c.tid[2], 5, SCHED_OTHER));
    end();
    stop_child(&c);
}

static void test_foreground(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH; /* even if it computes a lot */
    state(c.pid)->is_fg = true;
    policy_tick(policy, &snap, c.pid, true);
    CHECK(has(c.tid[0], root ? -5 : 0, SCHED_OTHER) && has(c.tid[2], root ? 0 : 5, SCHED_OTHER));
    pid_t kid = make_it_fork(&c); /* not a helper of it: inherits the boost, but may not keep it */
    see((pid_t[]){c.pid, kid, 0});
    state(c.pid)->is_fg = false;
    state(c.pid)->cls = HR_CLASS_INTERACTIVE;
    policy_tick(policy, &snap, 0, true);
    CHECK(has(c.tid[0], 0, SCHED_OTHER) && has(c.tid[2], 5, SCHED_OTHER));
    CHECK(has(kid, 0, SCHED_OTHER) && policy_changed(policy) == 0);
    end();
    kill(kid, SIGKILL);
    stop_child(&c);
}

/* Ch5 (affinity): batch jobs stay off the CPU of the foreground app. */
static void test_reserved_cpu(void)
{
    cpu_set_t all, now;
    CHECK(sched_getaffinity(0, sizeof(all), &all) == 0);
    if (!CPU_ISSET(1, &all) || CPU_COUNT(&all) < 4)
        return; /* with fewer CPUs none is reserved */
    child_t fg = start_child(), batch = start_child();
    begin(&(policy_options_t){.reserve_core = true});
    see((pid_t[]){fg.pid, batch.pid, 0});
    state(batch.pid)->cls = HR_CLASS_BATCH;
    state(fg.pid)->is_fg = true;
    state(fg.pid)->last.processor = 1;
    policy_tick(policy, &snap, fg.pid, true);
    CHECK(sched_getaffinity(batch.tid[1], sizeof(now), &now) == 0);
    CHECK(!CPU_ISSET(1, &now) && CPU_COUNT(&now) == CPU_COUNT(&all) - 1);
    CHECK(sched_getaffinity(fg.pid, sizeof(now), &now) == 0 && CPU_EQUAL(&now, &all));
    policy_tick(policy, &snap, 0, false);
    CHECK(sched_getaffinity(batch.tid[1], sizeof(now), &now) == 0 && CPU_EQUAL(&now, &all));
    end();
    stop_child(&fg);
    stop_child(&batch);
}

/* Ch4: the main thread may end while the others go on. The process then looks like a zombie. */
static void test_main_thread_has_ended(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(write(c.fd, "x", 1) == 1);
    for (int i = 0; i < 100 && procs[0].state != 'Z'; i++) {
        usleep(10000);
        see((pid_t[]){c.pid, 0});
    }
    CHECK(procs[0].state == 'Z' && procs[0].num_threads == THREADS);
    policy_tick(policy, &snap, 0, true);
    CHECK(policy_changed(policy) == 1 && has(c.tid[1], 10, SCHED_BATCH));
    policy_tick(policy, &snap, 0, false);
    CHECK(policy_changed(policy) == 0);
    CHECK(restored(c.tid[1], 0, 10) && restored(c.tid[2], 5, 15));
    end();
    stop_child(&c);
}

/* Ch3: a real zombie has nothing left to restore, so it must not count as changed for ever. */
static void test_zombie(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(policy_changed(policy) == 1 && kill(c.pid, SIGKILL) == 0);
    for (int i = 0; i < 100 && (procs[0].state != 'Z' || procs[0].num_threads > 1); i++) {
        usleep(10000);
        see((pid_t[]){c.pid, 0});
    }
    CHECK(procs[0].state == 'Z' && procs[0].num_threads == 1);
    CHECK(policy_tick(policy, &snap, 0, false) && policy_changed(policy) == 0);
    end();
    stop_child(&c);
}

/* A changed process is missing in a snapshot, although it has not exited. */
static void test_lost_sight(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(has(c.tid[2], 15, SCHED_BATCH));
    see((pid_t[]){0});
    CHECK(restored(c.tid[0], 0, 10) && restored(c.tid[2], 5, 15));
    end();
    stop_child(&c);
}

/* The last line of defence, below all the rules. */
static void test_setter_refuses(void)
{
    sched_settings_t now, want;
    CHECK(schedctl_get(0, &now) == 0);
    want = now;
    want.nice = 7;
    CHECK(schedctl_set(0, &now, &want) == EINVAL && schedctl_set(1, &now, &want) == EINVAL);
    child_t c = start_child();
    want = now;
    want.policy = SCHED_FIFO;
    CHECK(schedctl_set(c.pid, &now, &want) == EINVAL);
    want.policy = SCHED_RR;
    CHECK(schedctl_set(c.pid, &now, &want) == EINVAL && has(c.pid, 0, SCHED_OTHER));
    stop_child(&c);
}

static size_t records_on_disk(void)
{
    change_t **list;
    size_t n;
    CHECK(statefile_read(statefile_dir(), &list, &n));
    for (size_t i = 0; i < n; i++)
        change_free(list[i]);
    free(list);
    return n;
}

/* The state file follows every record that comes or goes, also if nothing is changed right now. */
static void test_file_is_up_to_date(void)
{
    child_t c = start_child();
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(records_on_disk() == 1);
    pid_t kid = make_it_fork(&c); /* has inherited the changes */
    see((pid_t[]){c.pid, kid, 0});
    policy_tick(policy, &snap, 0, true);
    CHECK(records_on_disk() == 2);
    kill(kid, SIGKILL);
    see((pid_t[]){c.pid, 0});
    policy_tick(policy, &snap, 0, true);
    CHECK(records_on_disk() == 1);
    state(c.pid)->cls = HR_CLASS_INTERACTIVE;
    for (int i = 0; i < 10; i++)
        policy_tick(policy, &snap, 0, true);
    CHECK(records_on_disk() == 0);
    end();
    stop_child(&c);
}

/* The daemon is killed in the middle of its work; "headroomd --restore" cleans up after it. */
static void test_crash(void)
{
    child_t c = start_child();
    pid_t daemon = fork();
    if (daemon == 0) {
        begin(&(policy_options_t){0});
        see((pid_t[]){c.pid, 0});
        state(c.pid)->cls = HR_CLASS_BATCH;
        policy_tick(policy, &snap, 0, true);
        _exit(hr_checks_failed); /* no cleaning up */
    }
    int status;
    CHECK(waitpid(daemon, &status, 0) == daemon && status == 0);
    CHECK(has(c.tid[0], 10, SCHED_BATCH) && has(c.tid[2], 15, SCHED_BATCH));
    change_t **list;
    size_t n;
    CHECK(statefile_read(statefile_dir(), &list, &n) && n == 1);
    CHECK(list[0]->pid == c.pid && list[0]->n_orig == 2); /* one thread differs from the others */
    CHECK(list[0]->orig[1].tid == c.tid[2] && list[0]->orig[1].s.nice == 5);
    change_free(list[0]);
    free(list);

    CHECK(policy_restore(&cfg));
    CHECK(restored(c.tid[0], 0, 10) && restored(c.tid[1], 0, 10) && restored(c.tid[2], 5, 15));
    CHECK(statefile_read(statefile_dir(), &list, &n) && n == 0); /* the file is gone */
    stop_child(&c);
}

static void test_only_one_daemon(void)
{
    policy_options_t opt = {0};
    begin(&opt);
    pid_t second = fork();
    if (second == 0)
        _exit(policy_new(&cfg, &opt, table) == NULL ? 0 : 1);
    int status;
    CHECK(waitpid(second, &status, 0) == second && status == 0);
    end();
}

/* Only root can create a thread with a real-time policy. It must never be touched. */
static void test_realtime_threads(void)
{
    child_t c = start_child();
    struct sched_param priority = {.sched_priority = 1};
    CHECK(sched_setscheduler(c.tid[1], SCHED_FIFO, &priority) == 0);
    begin(&(policy_options_t){0});
    see((pid_t[]){c.pid, 0});
    state(c.pid)->cls = HR_CLASS_BATCH;
    policy_tick(policy, &snap, 0, true);
    CHECK(has(c.tid[0], 10, SCHED_BATCH) && sched_getscheduler(c.tid[1]) == SCHED_FIFO);
    policy_tick(policy, &snap, 0, false);
    CHECK(has(c.tid[0], 0, SCHED_OTHER) && sched_getscheduler(c.tid[1]) == SCHED_FIFO);
    end();
    stop_child(&c);
}

int main(void)
{
    char dir[] = "/tmp/hr_test_policy_XXXXXX";
    root = geteuid() == 0;
    CHECK(config_defaults(&cfg));
    CHECK(mkdtemp(dir) != NULL && setenv("XDG_RUNTIME_DIR", dir, 1) == 0);
    test_demote_and_restore();
    test_switched_off();
    test_children_inherit();
    test_protected_processes();
    test_the_user_has_the_last_word();
    test_dry_run();
    test_foreground();
    test_reserved_cpu();
    test_main_thread_has_ended();
    test_zombie();
    test_lost_sight();
    test_setter_refuses();
    test_file_is_up_to_date();
    test_crash();
    test_only_one_daemon();
    if (root)
        test_realtime_threads();
    config_free(&cfg);
    char command[64];
    snprintf(command, sizeof(command), "rm -rf %s", dir);
    CHECK(system(command) == 0);
    return test_summary(root ? "test_policy (as root)" : "test_policy");
}
