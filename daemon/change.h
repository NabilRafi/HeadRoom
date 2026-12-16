/*
 * daemon/change.h: what the daemon has changed about one process, and how the process was before.
 *
 * The daemon may be switched off at any time, so it writes down the settings of every thread before
 * it changes them (Ch4: the kernel schedules threads, and each has settings of its own).
 *
 * Only what the daemon itself has set is ever taken back. If the user or the program has chosen
 * another value in the meantime, for example with renice, that value stays.
 *
 * fork() and clone() copy the settings of their caller (Ch3, Ch4). So what a changed process starts
 * is born with the changed settings, and its own original settings have to be worked out.
 */
#ifndef HR_CHANGE_H
#define HR_CHANGE_H

#include "cgroup.h"
#include "hr_types.h"

/* What the daemon does with a kind of process (SPEC F4), relative to the settings it had before. */
typedef struct {
    int nice;     /* added to the nice value of every thread */
    bool batch;   /* SCHED_OTHER becomes SCHED_BATCH */
    bool group;   /* runs in the cgroup with the small weight */
    int skip_cpu; /* does not run on this CPU; -1: runs on all */
} treatment_t;

#define UNTREATED ((treatment_t){.skip_cpu = -1})

bool treatment_equal(const treatment_t *a, const treatment_t *b);

typedef struct {
    pid_t tid;
    sched_settings_t s;
} thread_orig_t;

typedef struct change {
    pid_t pid;
    unsigned long long starttime; /* (pid, starttime) identifies the process */
    treatment_t now, before;      /* in effect, and until the last change */
    unsigned long since;          /* tick of the last change (policy.c) */
    bool from_file;               /* left behind by a daemon that was killed: now is not known */
    char *cgroup;                 /* its own cgroup; NULL: it is not to be moved */
    thread_orig_t *orig;          /* [0]: the main thread. The others only if they differ from it */
    size_t n_orig, cap_orig;
} change_t;

/* Starts a record for a process that has not been changed yet. NULL (logged) if there is no memory.
 */
change_t *change_new(pid_t pid, unsigned long long starttime);

/*
 * The record for a new child of a changed process. NULL if the child has inherited nothing: it was
 * forked when the parent had its own settings. dry_run: the parent was not really changed, so the
 * child is taken to be changed like the parent.
 */
change_t *change_inherited(const change_t *parent, pid_t pid, unsigned long long starttime,
                           bool dry_run);

/*
 * The record for a process that has inherited treatment t from an unknown parent that has exited.
 * The usual settings are taken for its own ones: nice 0, SCHED_OTHER, the root cgroup.
 */
change_t *change_orphan(pid_t pid, unsigned long long starttime, const treatment_t *t);

void change_free(change_t *c);

/* Notes the own settings of a thread; the first one is the main thread. False (logged): no memory.
 */
bool change_add_thread(change_t *c, pid_t tid, const sched_settings_t *s);

/*
 * Call this before every change_apply(): reads which threads there are and what their own settings
 * are. Changes nothing. Returns false if the process has exited. g: NULL without cgroups.
 */
bool change_learn(change_t *c, const cgroup_t *g);

/*
 * Takes all threads of the process from the treatment c->now to *want. can_raise: the daemon may
 * lower nice values. Returns 0 or the errno value of the last call that failed; threads that exit
 * in the meantime are no failure.
 */
int change_apply(change_t *c, const treatment_t *want, const cgroup_t *g, bool can_raise);

#endif /* HR_CHANGE_H */
