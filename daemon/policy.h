/*
 * daemon/policy.h: gives every process the priority that fits its class (SPEC F4).
 *
 * Ch5 (CPU scheduling): batch jobs get a higher nice value, the policy SCHED_BATCH and a cgroup
 * with a small weight, so they use the CPU time that the interactive programs leave. The foreground
 * app gets a lower nice value. Everything else keeps the settings it has always had.
 *
 * Safety: processes on the deny list are never touched, every original setting is on disk before it
 * is changed, and everything can be taken back at any time.
 */
#ifndef HR_POLICY_H
#define HR_POLICY_H

#include "config.h"
#include "hr_types.h"
#include "proctable.h"

typedef struct policy policy_t;

typedef struct {
    bool dry_run;      /* decide and report, but change nothing */
    bool verbose;      /* report every change */
    bool no_cgroup;    /* only nice, policy and affinity */
    bool reserve_core; /* keep batch jobs off the CPU of the foreground app */
} policy_options_t;

/*
 * Takes the lock, undoes what a daemon that was killed has left behind, and creates the cgroup. The
 * table must stay valid until policy_free(). Returns NULL (logged) if the daemon cannot work.
 */
policy_t *policy_new(const config_t *cfg, const policy_options_t *opt, proctable_t *table);

/*
 * Brings every process in line with the class it has in the table after the snapshot *snap. fg_pid:
 * the foreground process, 0 if not known. With enabled = false every change is taken back. Returns
 * false if the original settings cannot be saved; then nothing has been changed.
 */
bool policy_tick(policy_t *p, const snapshot_t *snap, pid_t fg_pid, bool enabled);

/* What the daemon does with a process at the moment: "boost", "demote", or "" if nothing. */
const char *policy_act(const proc_state_t *st);

/* The CPU that batch jobs are kept off, or -1. */
int policy_reserved_cpu(const policy_t *p);

/* How many processes have other settings than their own at the moment? */
size_t policy_changed(const policy_t *p);

/* Full mode: the daemon may also raise priorities, and lower them and raise them again. */
bool policy_full_mode(const policy_t *p);

/* After policy_tick(..., false): removes the cgroup and the state file and gives the lock back. */
void policy_free(policy_t *p);

/* headroomd --restore: only undoes what a daemon that was killed has left behind. Returns false if
 * that is not possible, because a daemon is at work or the state file is damaged. */
bool policy_restore(const config_t *cfg);

#endif /* HR_POLICY_H */
