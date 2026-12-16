/*
 * daemon/classifier.h: what kind of work does each process do? (SPEC F2 and F3)
 *
 * Ch5 (CPU scheduling): a CPU-bound process has long CPU bursts, an interactive one has many short
 * ones. The burst is the CPU time used per voluntary switch, that is, until the process blocks by
 * itself. The next burst is predicted as in SJF scheduling, with an exponential average:
 *     tau(n+1) = alpha * t(n) + (1 - alpha) * tau(n)
 *
 * Everything here works on numbers that were read before. It makes no system calls on other
 * processes, so it can be tested with made-up samples.
 */
#ifndef HR_CLASSIFIER_H
#define HR_CLASSIFIER_H

#include "config.h"
#include "hr_types.h"
#include "proctable.h"

typedef struct classifier classifier_t;

/*
 * cfg must stay valid as long as the classifier. self is the PID of the daemon: it and its
 * ancestors are never to be changed. Returns NULL (logged) if there is no memory.
 */
classifier_t *classifier_new(const config_t *cfg, pid_t self);
void classifier_free(classifier_t *c);

/*
 * Brings the states of all processes up to date with a new snapshot. fg_pid is the process that
 * owns the active window, 0 if it is not known. Returns false (logged) if there is no memory.
 */
bool classifier_tick(classifier_t *c, const snapshot_t *snap, pid_t fg_pid);

/* The states of all processes of the last snapshot. */
proctable_t *classifier_table(classifier_t *c);

/*
 * The class that decides how a process is treated: the foreground app counts as INTERACTIVE
 * whatever it does. A spawner and everything that it has started count as one BATCH job.
 */
hr_class_t class_effective(const proc_state_t *st);

const char *class_name(hr_class_t cls);

#endif /* HR_CLASSIFIER_H */
