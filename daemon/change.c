/* daemon/change.c: see change.h. */
#include "change.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "procread.h"
#include "schedctl.h"
#include "util.h"

#define MAX_PASSES 5

bool treatment_equal(const treatment_t *a, const treatment_t *b)
{
    return a->nice == b->nice && a->batch == b->batch && a->group == b->group &&
           a->skip_cpu == b->skip_cpu;
}

/* ---- settings ---- */

/* What a thread with the settings *own gets under treatment t. */
static sched_settings_t treated(const sched_settings_t *own, const treatment_t *t)
{
    sched_settings_t s = *own;
    if (!schedctl_is_fair(own->policy))
        return s;
    s.nice += t->nice;
    s.nice = s.nice < -20 ? -20 : s.nice > 19 ? 19 : s.nice;
    if (t->batch)
        s.policy = SCHED_BATCH;
    if (t->skip_cpu >= 0 && CPU_ISSET(t->skip_cpu, &s.cpus) && CPU_COUNT(&s.cpus) > 1)
        CPU_CLR(t->skip_cpu, &s.cpus);
    return s;
}

/*
 * The other way round: a thread was created by a thread with the settings *creator while treatment
 * t was in effect, and has the settings *cur now. What would it have without the treatment?
 */
static sched_settings_t untreated(const sched_settings_t *creator, const treatment_t *t,
                                  const sched_settings_t *cur)
{
    sched_settings_t inherited = treated(creator, t), own = *cur;
    if (cur->nice == inherited.nice)
        own.nice = creator->nice;
    else if (cur->nice - t->nice >= creator->nice && cur->nice - t->nice <= 19)
        own.nice = cur->nice - t->nice; /* it has moved on from there, like "nice -n 5" does */
    if (cur->policy == inherited.policy)
        own.policy = creator->policy;
    if (CPU_EQUAL(&cur->cpus, &inherited.cpus))
        own.cpus = creator->cpus;
    return own;
}

static bool same_settings(const sched_settings_t *a, const sched_settings_t *b)
{
    return a->nice == b->nice && a->policy == b->policy && CPU_EQUAL(&a->cpus, &b->cpus);
}

/* ---- records ---- */

bool change_add_thread(change_t *c, pid_t tid, const sched_settings_t *s)
{
    thread_orig_t *orig = grow(c->orig, &c->cap_orig, c->n_orig + 1, sizeof(*orig));
    if (orig == NULL) {
        log_error(errno, c->pid, "no memory for the settings of a thread");
        return false;
    }
    c->orig = orig;
    c->orig[c->n_orig++] = (thread_orig_t){.tid = tid, .s = *s};
    return true;
}

static const sched_settings_t *find_thread(const change_t *c, pid_t tid)
{
    for (size_t i = 0; i < c->n_orig; i++)
        if (c->orig[i].tid == tid)
            return &c->orig[i].s;
    return NULL;
}

change_t *change_new(pid_t pid, unsigned long long starttime)
{
    change_t *c = calloc(1, sizeof(*c));
    if (c == NULL)
        log_error(errno, pid, "no memory for the record of a process");
    else
        *c = (change_t){.pid = pid, .starttime = starttime, .now = UNTREATED, .before = UNTREATED};
    return c;
}

void change_free(change_t *c)
{
    if (c == NULL)
        return;
    free(c->cgroup);
    free(c->orig);
    free(c);
}

/* A record that starts with treatment t in effect. own: the settings of the main thread. */
static change_t *new_treated(pid_t pid, unsigned long long starttime, const treatment_t *t,
                             const sched_settings_t *own, const char *cgroup)
{
    change_t *c = change_new(pid, starttime);
    if (c == NULL)
        return NULL;
    c->now = c->before = *t;
    c->cgroup = cgroup != NULL ? strdup(cgroup) : NULL;
    if (change_add_thread(c, pid, own))
        return c;
    change_free(c);
    return NULL;
}

/* Does a new child look as if it had been forked while the parent was under treatment t? */
static bool forked_under(const change_t *parent, const treatment_t *t,
                         const sched_settings_t *child)
{
    sched_settings_t s = treated(&parent->orig[0].s, t);
    return child->nice == s.nice && child->policy == s.policy;
}

change_t *change_inherited(const change_t *parent, pid_t pid, unsigned long long starttime,
                           bool dry_run)
{
    sched_settings_t cur;
    if (parent->n_orig == 0 || schedctl_get(pid, &cur) != 0)
        return NULL;
    /* The parent may have been changed between the fork and now. */
    const treatment_t *t = &parent->now;
    if (!dry_run && !forked_under(parent, t, &cur) && forked_under(parent, &parent->before, &cur))
        t = &parent->before;
    if (treatment_equal(t, &UNTREATED))
        return NULL;
    sched_settings_t own = dry_run ? cur : untreated(&parent->orig[0].s, t, &cur);
    return new_treated(pid, starttime, t, &own, t->group ? parent->cgroup : NULL);
}

change_t *change_orphan(pid_t pid, unsigned long long starttime, const treatment_t *t)
{
    sched_settings_t usual = {.policy = SCHED_OTHER}, cur;
    if (sched_getaffinity(1, sizeof(usual.cpus), &usual.cpus) != 0 || schedctl_get(pid, &cur) != 0)
        return NULL;
    sched_settings_t own = untreated(&usual, t, &cur);
    return new_treated(pid, starttime, t, &own, t->group ? "" : NULL);
}

/* ---- threads ---- */

/* The threads of a process (Ch4) on the heap, or NULL if it has exited. */
static pid_t *list_threads(pid_t pid, size_t *n)
{
    char path[32];
    pid_t *tids = NULL;
    size_t cap = 0;
    *n = 0;
    snprintf(path, sizeof(path), "/proc/%d/task", (int)pid);
    DIR *dir = opendir(path);
    if (dir == NULL)
        return NULL;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        int tid;
        if (!parse_int(entry->d_name, 1, 1 << 22, &tid))
            continue; /* "." and ".." */
        pid_t *bigger = grow(tids, &cap, *n + 1, sizeof(*tids));
        if (bigger == NULL)
            break; /* the next pass sees what is missing */
        tids = bigger;
        tids[(*n)++] = tid;
    }
    closedir(dir);
    return tids;
}

/*
 * Makes the list of the threads' own settings anew, so that it does not grow with every thread that
 * comes and goes. If that fails, the old list stays.
 */
static bool learn_threads(change_t *c, const pid_t *tids, size_t n)
{
    change_t list = {.pid = c->pid};
    sched_settings_t cur, own;
    const sched_settings_t *known = find_thread(c, c->pid);
    bool ok = (known != NULL || schedctl_get(c->pid, &cur) == 0) &&
              change_add_thread(&list, c->pid, known != NULL ? known : &cur);
    for (size_t i = 0; ok && i < n; i++) {
        known = find_thread(c, tids[i]);
        if (tids[i] == c->pid || (known == NULL && schedctl_get(tids[i], &cur) != 0))
            continue; /* the main thread is there already, or the thread has just exited */
        own = known != NULL ? *known : untreated(&list.orig[0].s, &c->now, &cur);
        if (!same_settings(&own, &list.orig[0].s))
            ok = change_add_thread(&list, tids[i], &own);
    }
    if (!ok) {
        free(list.orig);
        return false;
    }
    free(c->orig);
    c->orig = list.orig;
    c->n_orig = list.n_orig;
    c->cap_orig = list.cap_orig;
    return true;
}

bool change_learn(change_t *c, const cgroup_t *g)
{
    size_t n;
    proc_sample_t p;
    if (!procread_stat(c->pid, &p) || p.starttime != c->starttime)
        return false; /* it has exited, and perhaps its PID has a new owner */
    if (c->from_file)
        return true; /* the file says it all */
    pid_t *tids = list_threads(c->pid, &n);
    bool ok = tids != NULL && learn_threads(c, tids, n);
    free(tids);
    if (ok && !c->now.group) {
        free(c->cgroup);
        c->cgroup = g != NULL ? cgroup_to_leave(c->pid) : NULL;
    }
    return ok;
}

/* ---- changing ---- */

static int change_thread(const change_t *c, pid_t tid, const treatment_t *want, bool can_raise)
{
    sched_settings_t cur;
    int err = schedctl_get(tid, &cur);
    if (err != 0)
        return err;
    const sched_settings_t *own = find_thread(c, tid);
    if (own == NULL)
        own = &c->orig[0].s;
    if (!schedctl_is_fair(cur.policy) || !schedctl_is_fair(own->policy))
        return 0; /* real-time threads and SCHED_IDLE: never touched */
    sched_settings_t from = treated(own, &c->now), to = treated(own, want), next = cur;
    if (cur.nice == from.nice || c->from_file)
        next.nice = to.nice;
    if (cur.policy == from.policy || c->from_file)
        next.policy = to.policy;
    if (CPU_EQUAL(&cur.cpus, &from.cpus) || c->from_file)
        next.cpus = to.cpus;
    if (next.nice < cur.nice && !can_raise)
        next.nice = cur.nice;
    return schedctl_set(tid, &cur, &next);
}

/*
 * While one thread is being changed, another one can start a third, which then still has the old
 * settings. So the threads are gone through until there is nothing left to change. From then on new
 * threads inherit the new settings.
 */
static int change_threads(const change_t *c, const treatment_t *want, bool can_raise)
{
    int err = 0;
    for (int pass = 0; pass < MAX_PASSES; pass++) {
        unsigned long before = schedctl_count();
        size_t n;
        pid_t *tids = list_threads(c->pid, &n);
        if (tids == NULL)
            return ESRCH;
        err = 0;
        for (size_t i = 0; i < n; i++) {
            int failed = change_thread(c, tids[i], want, can_raise);
            if (failed != 0 && failed != ESRCH)
                err = failed;
        }
        free(tids);
        if (schedctl_count() == before)
            break;
    }
    return err;
}

/*
 * Into the group last and out of it first. Then a child that is forked in between never sits in the
 * group with its own priority, where nobody would recognise it as changed.
 */
int change_apply(change_t *c, const treatment_t *want, const cgroup_t *g, bool can_raise)
{
    int err = 0;
    if (g != NULL && c->now.group && !want->group && c->cgroup != NULL && cgroup_has(g, c->pid))
        err = cgroup_give_back(g, c->pid, c->cgroup);
    int failed = change_threads(c, want, can_raise);
    if (failed != 0)
        err = failed;
    if (g != NULL && !c->now.group && want->group && c->cgroup != NULL) {
        failed = cgroup_take(g, c->pid);
        if (failed != 0)
            err = failed;
    }
    c->before = c->now;
    c->now = *want;
    c->from_file = false;
    return err;
}
