/* daemon/policy.c: see policy.h. */
#include "policy.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "change.h"
#include "classifier.h"
#include "log.h"
#include "procread.h"
#include "schedctl.h"
#include "statefile.h"
#include "util.h"

#define KEEP_RECORD_TICKS 5 /* a child that was forked before a change can show up a bit later */
#define RESERVE_FOR_S 5     /* the reserved CPU is chosen anew after this time */
#define RESERVE_MIN_CPUS 4  /* with fewer CPUs, one of them is too much to give away */
#define MAX_ANCESTORS 64

typedef struct {
    proc_state_t *st;
    treatment_t want;
} task_t;

struct policy {
    const config_t *cfg;
    policy_options_t opt;
    proctable_t *table;
    const char *dir; /* for the state file; NULL in a dry run */
    int lock;
    cgroup_t group;
    bool has_group, can_raise;
    long n_cpus;
    int reserved_cpu; /* -1: none */
    double reserved_since, start;
    unsigned long tick;
    task_t *tasks; /* what is to be changed in this tick */
    size_t cap_tasks;
    bool file_is_old; /* a record has come or gone since the state file was written */
    bool undone;      /* the state file of a daemon that was killed could be read */
};

static const treatment_t untreated = {.skip_cpu = -1};

static const treatment_t *in_effect(const proc_state_t *st)
{
    return st->change != NULL ? &st->change->now : &untreated;
}

static const char *name_of(const treatment_t *t)
{
    if (treatment_equal(t, &untreated))
        return "";
    return t->nice < 0 ? "boost" : "demote";
}

const char *policy_act(const proc_state_t *st)
{
    return name_of(in_effect(st));
}

static const cgroup_t *group_of(const policy_t *p)
{
    return p->has_group ? &p->group : NULL;
}

static void drop_record(policy_t *p, proc_state_t *st)
{
    p->file_is_old = p->file_is_old || st->change != NULL;
    change_free(st->change);
    st->change = NULL;
}

/* Gives a process its own settings back. An error is logged, unless the process has exited. */
static bool restore(const policy_t *p, change_t *c)
{
    int err = change_apply(c, &untreated, group_of(p), p->can_raise);
    if (err != 0 && err != ESRCH)
        log_error(err, c->pid, "cannot restore the settings");
    return err == 0;
}

/*
 * The table forgets a process that is not in the latest snapshot. Nearly always it has exited. If
 * the sampler has only failed to read it, this is the last chance to take the changes back.
 */
static void on_forget(proc_state_t *st, void *policy)
{
    policy_t *p = policy;
    if (!p->opt.dry_run && !treatment_equal(in_effect(st), &untreated) &&
        change_learn(st->change, group_of(p)))
        restore(p, st->change);
    drop_record(p, st);
}

/* ---- who gets what ---- */

static treatment_t demoted(const policy_t *p)
{
    return (treatment_t){.nice = p->cfg->batch_nice,
                         .batch = p->cfg->batch_policy != 0,
                         .group = p->has_group,
                         .skip_cpu = p->reserved_cpu};
}

static treatment_t choose(const policy_t *p, const proc_state_t *st)
{
    treatment_t t = untreated;
    if (st->denied)
        return t;
    if (st->is_fg) {
        t.nice = p->can_raise ? p->cfg->fg_nice : 0;
        return t;
    }
    switch (class_effective(st)) {
    case HR_CLASS_BATCH:
        return demoted(p);
    case HR_CLASS_UNKNOWN: /* just born: what it has inherited from a batch job is a good guess */
        return in_effect(st)->nice >= 0 ? *in_effect(st) : t;
    default:
        return t; /* also IDLE: such a process would be slow to wake up, and it frees no CPU time */
    }
}

/*
 * Ch5 (processor affinity): with the option reserve_core, batch jobs stay off the CPU on which the
 * foreground app ran last, so it finds a free CPU and a warm cache when it wakes up.
 */
static void choose_reserved_cpu(policy_t *p, const snapshot_t *snap, pid_t fg_pid)
{
    const proc_state_t *fg = fg_pid > 0 ? proctable_find(p->table, fg_pid) : NULL;
    if (!p->opt.reserve_core || fg == NULL || p->n_cpus < RESERVE_MIN_CPUS) {
        p->reserved_cpu = -1;
    } else if (p->reserved_cpu < 0 || snap->t_mono - p->reserved_since >= RESERVE_FOR_S) {
        p->reserved_cpu = fg->last.processor;
        p->reserved_since = snap->t_mono;
    }
}

/* ---- changing processes ---- */

/* Ch3: fork() copies the scheduling settings, so a new child of a changed process is changed, too.
 */
static void adopt(policy_t *p, proc_state_t *st)
{
    const proc_sample_t *now = &st->last;
    const proc_state_t *parent = proctable_find(p->table, now->ppid);
    treatment_t t = demoted(p);
    if (parent != NULL && parent->change != NULL)
        st->change = change_inherited(parent->change, now->pid, now->starttime, p->opt.dry_run);
    else if (p->has_group && now->policy == SCHED_BATCH && cgroup_has(&p->group, now->pid))
        st->change = change_orphan(now->pid, now->starttime, &t);
    p->file_is_old = p->file_is_old || st->change != NULL;
}

static bool is_own_process(pid_t pid)
{
    char path[32];
    struct stat info;
    snprintf(path, sizeof(path), "/proc/%d", (int)pid);
    return stat(path, &info) == 0 && info.st_uid == geteuid();
}

/* Notes the original settings of a process. False: it has exited or must be left alone. */
static bool prepare(policy_t *p, proc_state_t *st)
{
    if (st->change == NULL) {
        st->hands_off = !p->can_raise && !is_own_process(st->last.pid);
        if (!st->hands_off)
            st->change = change_new(st->last.pid, st->last.starttime);
    }
    return st->change != NULL && change_learn(st->change, group_of(p));
}

static void report(const policy_t *p, const proc_state_t *st, const treatment_t *want)
{
    const char *what = name_of(want);
    char details[128] = "", cpu[32] = "";
    if (treatment_equal(want, &untreated)) {
        what = "restore";
    } else {
        if (want->skip_cpu >= 0)
            snprintf(cpu, sizeof(cpu), ", not on CPU %d", want->skip_cpu);
        snprintf(details, sizeof(details), ": nice %d%+d%s%s%s", st->change->orig[0].s.nice,
                 want->nice, want->batch ? ", SCHED_BATCH" : "",
                 want->group && st->change->cgroup != NULL ? ", cgroup " CGROUP_NAME : "", cpu);
    }
    log_info("%.1f s: %s%s pid %d (%s)%s", now_s(CLOCK_MONOTONIC) - p->start,
             p->opt.dry_run ? "would " : "", what, (int)st->last.pid, st->last.comm, details);
}

static void carry_out(policy_t *p, proc_state_t *st, const treatment_t *want)
{
    change_t *c = st->change;
    if (p->opt.verbose || p->opt.dry_run)
        report(p, st, want);
    c->since = p->tick;
    if (p->opt.dry_run) {
        c->before = c->now;
        c->now = *want;
        return;
    }
    int err = change_apply(c, want, group_of(p), p->can_raise);
    sched_settings_t now;
    if (schedctl_get(c->pid, &now) == 0) { /* for the GUI: what the kernel really has set */
        st->last.nice = now.nice;
        st->last.policy = now.policy;
    }
    if (err == 0 || err == ESRCH)
        return; /* ESRCH: it has just exited, which is normal */
    log_error(err, c->pid, "cannot change the settings of %s", st->last.comm);
    st->hands_off = err == EPERM || err == EACCES;
}

/* The originals go to disk before anything is changed. */
static bool save_originals(policy_t *p)
{
    change_t **list = NULL;
    size_t n = 0, cap = 0, pos = 0;
    bool ok = true;
    for (proc_state_t *st; ok && (st = proctable_next(p->table, &pos)) != NULL;) {
        if (st->change == NULL)
            continue;
        change_t **bigger = grow(list, &cap, n + 1, sizeof(*list));
        ok = bigger != NULL;
        if (ok) {
            list = bigger;
            list[n++] = st->change;
        }
    }
    ok = ok && statefile_write(p->dir, list, n);
    free(list);
    return ok;
}

/*
 * Ch3: a zombie has exited and only waits for its parent to take note. But a program can also end
 * just its main thread. Then it looks the same, while its other threads go on.
 */
static bool has_exited(const proc_sample_t *now)
{
    return now->state == 'Z' && now->num_threads <= 1;
}

/* Adds a process to the list of this tick if its treatment is to change. */
static bool plan(policy_t *p, proc_state_t *st, bool enabled, size_t *n)
{
    if (st->fresh && st->change == NULL)
        adopt(p, st);
    treatment_t want = enabled ? choose(p, st) : untreated;
    if (treatment_equal(&want, in_effect(st))) {
        if (st->change != NULL && treatment_equal(&want, &untreated) &&
            p->tick - st->change->since > KEEP_RECORD_TICKS)
            drop_record(p, st);
        return true;
    }
    if ((st->hands_off && !treatment_equal(&want, &untreated)) || !prepare(p, st))
        return true;
    task_t *tasks = grow(p->tasks, &p->cap_tasks, *n + 1, sizeof(*tasks));
    if (tasks == NULL) {
        log_error(errno, 0, "no memory to change processes");
        return false;
    }
    p->tasks = tasks;
    p->tasks[(*n)++] = (task_t){.st = st, .want = want};
    return true;
}

bool policy_tick(policy_t *p, const snapshot_t *snap, pid_t fg_pid, bool enabled)
{
    size_t n = 0;
    bool ok = true;
    p->tick++;
    choose_reserved_cpu(p, snap, fg_pid);
    /* The snapshot is in the order of the PIDs, so parents come before their children. */
    for (size_t i = 0; ok && i < snap->n_procs; i++) {
        proc_state_t *st = proctable_find(p->table, snap->procs[i].pid);
        if (st == NULL)
            continue;
        if (has_exited(&snap->procs[i]))
            drop_record(p, st);
        else
            ok = plan(p, st, enabled, &n);
    }
    if (p->dir != NULL && (n > 0 || p->file_is_old)) {
        bool saved = save_originals(p);
        p->file_is_old = !saved;
        if (!saved && enabled)
            return false;
    }
    for (size_t i = 0; i < n; i++)
        carry_out(p, p->tasks[i].st, &p->tasks[i].want);
    return ok;
}

size_t policy_changed(const policy_t *p)
{
    size_t n = 0, pos = 0;
    for (const proc_state_t *st; (st = proctable_next(p->table, &pos)) != NULL;)
        n += !treatment_equal(in_effect(st), &untreated);
    return n;
}

int policy_reserved_cpu(const policy_t *p)
{
    return p->reserved_cpu;
}

bool policy_full_mode(const policy_t *p)
{
    return p->can_raise;
}

/* ---- leftovers ---- */

static const change_t *find_record(change_t *const *list, size_t n, const proc_sample_t *process)
{
    for (size_t i = 0; i < n; i++)
        if (list[i]->pid == process->pid && list[i]->starttime == process->starttime)
            return list[i];
    return NULL;
}

/* The record of the nearest ancestor that has one, or NULL. */
static const change_t *record_of_ancestor(change_t *const *list, size_t n, pid_t ppid)
{
    proc_sample_t process;
    for (int i = 0; i < MAX_ANCESTORS && ppid > 1 && procread_stat(ppid, &process); i++) {
        const change_t *c = find_record(list, n, &process);
        if (c != NULL)
            return c;
        ppid = process.ppid;
    }
    return NULL;
}

/* Gives a process in the group the settings of the ancestor it has most likely inherited from. */
static void expel(policy_t *p, change_t *const *list, size_t n, pid_t pid)
{
    proc_sample_t process;
    treatment_t t = demoted(p);
    change_t *c = procread_stat(pid, &process) ? change_orphan(pid, process.starttime, &t) : NULL;
    if (c == NULL)
        return; /* it has exited */
    const change_t *like = record_of_ancestor(list, n, process.ppid);
    if (like != NULL && like->cgroup != NULL) {
        free(c->cgroup);
        c->cgroup = strdup(like->cgroup);
        c->orig[0].s = like->orig[0].s;
    }
    c->from_file = true; /* no conditions: whatever it has now is not its own */
    restore(p, c);
    change_free(c);
}

/*
 * Nobody but the daemon puts processes into its cgroup. Whoever is still in there was forked by a
 * changed process and has not been noticed in time. They may go on forking while this runs.
 */
static void empty_group(policy_t *p, change_t *const *list, size_t n_list)
{
    size_t n = 1;
    for (int round = 0; round < 10 && n > 0; round++) {
        pid_t *pids = cgroup_members(&p->group, &n);
        for (size_t i = 0; i < n; i++)
            expel(p, list, n_list, pids[i]);
        free(pids);
    }
}

/* Undoes what a daemon that was killed has left behind. Returns false if the file is of no use. */
static bool undo_leftovers(policy_t *p)
{
    change_t **list;
    size_t n, restored = 0;
    bool ok = statefile_read(p->dir, &list, &n);
    for (size_t i = 0; i < n; i++) {
        if (change_learn(list[i], NULL)) /* it has not exited */
            restored += restore(p, list[i]);
    }
    if (p->has_group)
        empty_group(p, list, n);
    if (restored > 0)
        log_info("restored %zu processes that an earlier headroomd had changed", restored);
    for (size_t i = 0; i < n; i++)
        change_free(list[i]);
    free(list);
    statefile_remove(p->dir);
    return ok;
}

/* ---- start and end ---- */

/* Two daemons would take each other's changes for the own settings of the processes. */
static bool root_is_at_work(void)
{
    if (geteuid() == 0 || access(CGROUP_MOUNT CGROUP_NAME, F_OK) != 0)
        return false;
    log_info("a headroomd is at work as root, or was killed; then: sudo headroomd --restore");
    return true;
}

static bool open_resources(policy_t *p)
{
    p->can_raise = schedctl_can_raise();
    if (p->opt.dry_run) {
        snprintf(p->group.name, sizeof(p->group.name), "%s", CGROUP_NAME);
        p->has_group = geteuid() == 0 && !p->opt.no_cgroup;
        return true;
    }
    p->dir = root_is_at_work() ? NULL : statefile_dir();
    p->lock = p->dir != NULL ? statefile_lock(p->dir) : -1;
    if (p->lock < 0)
        return false;
    p->has_group =
        geteuid() == 0 && cgroup_open(&p->group, CGROUP_MOUNT, CGROUP_NAME, p->cfg->batch_weight);
    p->undone = undo_leftovers(p);
    if (p->has_group && p->opt.no_cgroup) { /* it was only needed to undo the leftovers */
        cgroup_close(&p->group);
        p->has_group = false;
    }
    return true;
}

policy_t *policy_new(const config_t *cfg, const policy_options_t *opt, proctable_t *table)
{
    policy_t *p = calloc(1, sizeof(*p));
    if (p == NULL) {
        log_error(errno, 0, "no memory for the policy engine");
        return NULL;
    }
    *p = (policy_t){.cfg = cfg, .opt = *opt, .table = table, .lock = -1, .reserved_cpu = -1};
    p->start = now_s(CLOCK_MONOTONIC);
    p->n_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    proctable_on_forget(table, on_forget, p);
    if (open_resources(p))
        return p;
    policy_free(p);
    return NULL;
}

void policy_free(policy_t *p)
{
    if (p == NULL)
        return;
    if (p->has_group && !p->opt.dry_run) {
        empty_group(p, NULL, 0);
        cgroup_close(&p->group);
    }
    if (p->lock >= 0) {
        if (policy_changed(p) == 0)
            statefile_remove(p->dir);
        else
            log_info("%zu processes could not be restored; try: headroomd --restore",
                     policy_changed(p));
        close(p->lock);
    }
    size_t pos = 0;
    for (proc_state_t *st; (st = proctable_next(p->table, &pos)) != NULL;)
        drop_record(p, st);
    proctable_on_forget(p->table, NULL, NULL);
    free(p->tasks);
    free(p);
}

bool policy_restore(const config_t *cfg)
{
    policy_options_t opt = {.verbose = true};
    proctable_t *table = proctable_new();
    policy_t *p = table != NULL ? policy_new(cfg, &opt, table) : NULL; /* does all the work */
    bool ok = p != NULL && p->undone;
    policy_free(p);
    proctable_free(table);
    return ok;
}
