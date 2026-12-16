/* daemon/classifier.c: see classifier.h. The rules are explained in docs/ARCHITECTURE.md 5. */
#include "classifier.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"

#define D_SAMPLES 10     /* the share of disk waits is taken over this many samples */
#define MAX_ANCESTORS 64 /* a limit for walking up the process tree */

struct classifier {
    const config_t *cfg;
    pid_t self;
    proctable_t *table;
    double clock_ticks; /* per second; unit of starttime */
    double period_ms;   /* between two snapshots */
    bool started;       /* the first snapshot has been seen */
};

const char *class_name(hr_class_t cls)
{
    static const char *const names[] = {"UNKNOWN", "INTERACTIVE", "BATCH", "IO_BOUND", "IDLE"};
    return names[cls];
}

hr_class_t class_effective(const proc_state_t *st)
{
    if (st->is_fg)
        return HR_CLASS_INTERACTIVE;
    return st->spawner || st->of_spawner ? HR_CLASS_BATCH : st->cls;
}

/* ---- features of one process ---- */

/* Counters never go down, unless the sampler had lost sight of the process and started again. */
static double grown(unsigned long long now, unsigned long long before)
{
    return now > before ? (double)(now - before) : 0;
}

/*
 * Ch5: a CPU burst lasts until the process gives up the CPU by itself, to wait for something. If it
 * has not done that since the last reading, the burst goes on and gets longer. That matters for a
 * job that gets little CPU time because the daemon has demoted it: its bursts are still long.
 * Everything above one period is simply long, so the burst ends there.
 */
static void update_burst(const classifier_t *c, proc_state_t *st, double run_ms, double vol)
{
    double a = c->cfg->alpha;
    st->burst_ms += run_ms;
    if (st->burst_ms > c->period_ms)
        st->burst_ms = c->period_ms;
    double t = st->burst_ms / (vol > 1 ? vol : 1);
    /* The exponential average tau(n+1) = a*t(n) + (1-a)*tau(n), starting at the first burst. */
    st->tau_burst_ms = st->tau_burst_ms > 0 ? a * t + (1 - a) * st->tau_burst_ms : t;
    if (vol > 0)
        st->burst_ms = 0;
}

/*
 * What has the process done in the last dt seconds? st->last holds the counters from before that
 * time. Returns false if it has not run at all.
 */
static bool measure(const classifier_t *c, proc_state_t *st, const proc_sample_t *now, double dt)
{
    double run_ms = grown(now->run_ns, st->last.run_ns) / 1e6;
    double wait_ms = grown(now->wait_ns, st->last.wait_ns) / 1e6;
    double vol = grown(now->vol_cs, st->last.vol_cs);
    double nonvol = grown(now->nonvol_cs, st->last.nonvol_cs);

    st->cpu_share = run_ms / 1e3 / dt;
    st->run_share = (run_ms + wait_ms) / 1e3 / dt; /* demand: the CPU time it got or wanted */
    st->vol_ratio = vol + nonvol > 0 ? vol / (vol + nonvol) : 0;
    if (run_ms > 0)
        update_burst(c, st, run_ms, vol);
    /* Ch3 (process states): D is a wait that cannot be interrupted, mostly for a disk. */
    st->d_hist = (st->d_hist << 1 | (now->state == 'D')) & ((1U << D_SAMPLES) - 1);
    st->d_state_share = (double)__builtin_popcount(st->d_hist) / D_SAMPLES;
    return run_ms > 0;
}

static bool is_idle(const classifier_t *c, const proc_state_t *st)
{
    return st->idle_ticks * c->period_ms >= c->cfg->idle_after_s * 1e3;
}

/* A process that is ready to run (R) is not idle, however little CPU time it gets. */
static void count_idle_tick(const config_t *cfg, proc_state_t *st, char state)
{
    bool idle = st->cpu_share * 100 < cfg->idle_cpu_pct && state != 'R';
    st->idle_ticks = idle ? st->idle_ticks + 1 : 0;
}

/* The class that the latest features speak for, or UNKNOWN if they say nothing. */
static hr_class_t candidate(const classifier_t *c, const proc_state_t *st, bool ran)
{
    const config_t *cfg = c->cfg;
    if (is_idle(c, st))
        return HR_CLASS_IDLE;
    if (st->d_state_share * 100 > cfg->io_d_state_pct)
        return HR_CLASS_IO_BOUND;
    if (!ran)
        return HR_CLASS_UNKNOWN;
    bool long_bursts = st->tau_burst_ms > cfg->batch_burst_ms;
    if (st->run_share * 100 > cfg->batch_runnable_pct && long_bursts &&
        st->vol_ratio < cfg->batch_max_vol_ratio)
        return HR_CLASS_BATCH;
    /* Still in the first CPU burst that we see, e.g. just born: too early to tell how long it gets.
     */
    if (st->cls == HR_CLASS_UNKNOWN && st->vol_ratio == 0 && !long_bursts)
        return HR_CLASS_UNKNOWN;
    return HR_CLASS_INTERACTIVE;
}

/*
 * The first class is given at once, so that short jobs are caught in time. After that a change
 * needs several samples in a row that agree (hysteresis), so that classes do not flap.
 */
static void decide(const config_t *cfg, proc_state_t *st, hr_class_t cls)
{
    if (cls == HR_CLASS_UNKNOWN)
        return;
    if (cls != st->pending_cls)
        st->pending_count = 0;
    st->pending_cls = cls;
    st->pending_count++;
    if (cls == st->cls || (st->cls != HR_CLASS_UNKNOWN && st->pending_count < cfg->confirm_samples))
        return;
    st->prev_cls = st->cls;
    st->cls = cls;
    st->changed = true;
}

/* Digests a full reading. age is how long the process has existed, in seconds. */
static void digest(classifier_t *c, proc_state_t *st, const proc_sample_t *now, bool is_new,
                   double age)
{
    double dt = now->t - st->last.t;
    if (is_new) {
        /* Ch3: the counters of a process start at zero when it is created, so the first reading of
         * a young process already covers a window of time: its life so far. What an old process
         * has done in hours says little about now, so that one needs a second reading. A process
         * can be found one tick late, which makes a young one up to two periods old. */
        st->young = c->started && age < 2 * c->period_ms / 1e3;
        dt = age > 0.01 ? age : 0.01;
    }
    if (!is_new || st->young) {
        if (dt <= 0)
            return;
        bool ran = measure(c, st, now, dt);
        count_idle_tick(c->cfg, st, now->state);
        decide(c->cfg, st, candidate(c, st, ran));
    }
    st->last = *now;
}

/*
 * The process was not read again. Either it has used less than 1% of a CPU since its last full
 * reading, or it has been busy for so long that it is only read on every second tick.
 */
static void digest_quiet(classifier_t *c, proc_state_t *st, const proc_sample_t *now, double t)
{
    double dt = t - st->last.t;
    st->cpu_share = dt > 0 ? grown(now->cpu_ns, st->last.cpu_ns) / 1e9 / dt : 0;
    count_idle_tick(c->cfg, st, now->state);
    if (st->cpu_share * 100 < c->cfg->idle_cpu_pct)
        st->run_share = st->cpu_share;
    if (is_idle(c, st))
        decide(c->cfg, st, HR_CLASS_IDLE);
}

/* ---- the process tree (Ch3) ---- */

static proc_state_t *parent_of(classifier_t *c, const proc_state_t *st)
{
    return st->last.ppid > 0 ? proctable_find(c->table, st->last.ppid) : NULL;
}

/* What depends on the name of a process. Comparing names costs time, so the result is kept. */
static void update_by_name(const classifier_t *c, proc_state_t *st)
{
    st->denied = st->ours || st->last.pid == 1 || name_list_has(&c->cfg->deny, st->last.comm);
    /* Shells and terminals: what they start is a job of its own, not a part of them. */
    st->shell = name_list_has(&c->cfg->spawner_never, st->last.comm);
}

/* The daemon and everything that started it: sudo, the shell, the terminal or the GUI. */
static void find_ours(classifier_t *c)
{
    proc_state_t *st = proctable_find(c->table, c->self);
    for (int i = 0; st != NULL && i < MAX_ANCESTORS; st = parent_of(c, st), i++) {
        st->ours = st->denied = true;
    }
}

/*
 * SPEC F3: the process that owns the active window is the foreground app, and so are its helpers,
 * for example the processes of a browser that draw the pages. A program that was started from a
 * shell is not a helper, even if the shell runs in the active window: if you start a compiler in
 * a terminal, the compiler is still background work.
 */
static bool is_foreground(classifier_t *c, const proc_state_t *st, pid_t fg_pid)
{
    for (int i = 0; st != NULL && i < MAX_ANCESTORS; st = parent_of(c, st), i++) {
        if (st->last.pid == fg_pid)
            return true;
        if (st->shell)
            return false;
    }
    return false;
}

/* ---- spawners ---- */

/* One more CPU-bound child at time t. The last 8 times are kept in a ring. */
static void add_credit(const config_t *cfg, proc_state_t *st, double t)
{
    const int size = sizeof(st->credit_t) / sizeof(st->credit_t[0]);
    st->credit_t[st->n_credits % size] = t;
    st->n_credits++;
    st->job_t = t;
    if (st->n_credits >= cfg->spawner_credits &&
        t - st->credit_t[(st->n_credits - cfg->spawner_credits) % size] <= cfg->spawner_window_s)
        st->spawner = true;
}

/* A spawner stays one as long as its jobs run, even if each of them takes a minute. */
static void expire_spawner(const config_t *cfg, proc_state_t *st, double t)
{
    if (st->spawner && t - st->job_t > cfg->spawner_window_s)
        st->spawner = false;
}

/*
 * A compiler run lasts a second or two. Until it has been classified and changed, much of that is
 * over. But a child inherits the priority of its parent (Ch3: fork()), so the parent of many such
 * jobs (make) is treated as BATCH itself, and its next children start that way.
 *
 * That includes the processes in between. gcc, which make starts and which starts the compiler,
 * looks interactive because it only waits. At normal priority, it would pass that on.
 */
static void find_spawner(classifier_t *c, proc_state_t *st, double t)
{
    const proc_state_t *child = st;
    st->of_spawner = false;
    for (int i = 0; i < MAX_ANCESTORS && !child->denied && !child->shell; i++) {
        proc_state_t *parent = parent_of(c, child);
        if (parent == NULL)
            return;
        if (parent->spawner) {
            st->of_spawner = true;
            if (st->cls != HR_CLASS_BATCH)
                return;
            parent->job_t = t; /* one of its jobs is still at work */
        }
        child = parent;
    }
}

static void credit_ancestors(classifier_t *c, const proc_state_t *child, double t)
{
    proc_state_t *st = parent_of(c, child);
    for (int i = 0; st != NULL && i < MAX_ANCESTORS; st = parent_of(c, st), i++) {
        if (st->denied || st->is_fg || st->shell)
            return;
        add_credit(c->cfg, st, t);
    }
}

/* ---- the tick ---- */

static bool update_process(classifier_t *c, const snapshot_t *snap, const proc_sample_t *now)
{
    bool is_new;
    proc_state_t *st = proctable_see(c->table, now->pid, now->starttime, &is_new);
    if (st == NULL)
        return false;
    st->changed = false;
    st->fresh = is_new;
    /* The time stamp tells whether the sample contains a full reading that is new to us. The flag
     * now->detailed does not: the snapshot it was set in may have been dropped (Ch6, ringbuf.h). */
    if (is_new || now->t > st->last.t) {
        /* A program that replaces itself (execve) goes on under another name. */
        bool renamed = strcmp(st->last.comm, now->comm) != 0;
        double uptime = snap->t_boot + (now->t - snap->t_mono);
        digest(c, st, now, is_new, uptime - (double)now->starttime / c->clock_ticks);
        if (is_new || renamed)
            update_by_name(c, st);
    } else {
        digest_quiet(c, st, now, snap->t_mono);
    }
    return true;
}

bool classifier_tick(classifier_t *c, const snapshot_t *snap, pid_t fg_pid)
{
    bool ok = true;
    c->period_ms = snap->period_ms;
    proctable_begin(c->table);
    for (size_t i = 0; i < snap->n_procs; i++)
        ok = update_process(c, snap, &snap->procs[i]) && ok;
    proctable_end(c->table);

    if (!c->started)
        find_ours(c);
    c->started = true;
    proc_state_t *st;
    for (size_t pos = 0; (st = proctable_next(c->table, &pos)) != NULL;) {
        st->is_fg = fg_pid > 0 && is_foreground(c, st, fg_pid);
        expire_spawner(c->cfg, st, snap->t_mono);
    }
    for (size_t pos = 0; (st = proctable_next(c->table, &pos)) != NULL;) {
        if (!st->changed)
            continue;
        if (st->young && st->cls == HR_CLASS_BATCH)
            credit_ancestors(c, st, snap->t_mono);
        st->young = false; /* it has its first class now */
    }
    for (size_t pos = 0; (st = proctable_next(c->table, &pos)) != NULL;)
        find_spawner(c, st, snap->t_mono);
    return ok;
}

proctable_t *classifier_table(classifier_t *c)
{
    return c->table;
}

classifier_t *classifier_new(const config_t *cfg, pid_t self)
{
    classifier_t *c = calloc(1, sizeof(*c));
    proctable_t *table = proctable_new();
    if (c == NULL || table == NULL) {
        log_error(errno, 0, "cannot create the classifier");
        proctable_free(table);
        free(c);
        return NULL;
    }
    *c = (classifier_t){.cfg = cfg, .self = self, .table = table};
    c->clock_ticks = (double)sysconf(_SC_CLK_TCK);
    return c;
}

void classifier_free(classifier_t *c)
{
    if (c == NULL)
        return;
    proctable_free(c->table);
    free(c);
}
