/*
 * daemon/proctable.h: the daemon's memory of every process: a hash map (pid, starttime) ->
 * proc_state_t.
 *
 * Ch3 (processes): the kernel gives a PID to a new process once the old owner is gone, so a PID
 * alone does not identify a process. Together with the time at which the process started it does.
 */
#ifndef HR_PROCTABLE_H
#define HR_PROCTABLE_H

#include "hr_types.h"

typedef struct proctable proctable_t;

/* Returns NULL (logged) if there is no memory. */
proctable_t *proctable_new(void);
void proctable_free(proctable_t *t);

/*
 * fn is called with every state that is about to be forgotten, for example to free what belongs to
 * it. It must not use the table. fn = NULL ends that.
 */
typedef void (*proc_forget_fn)(proc_state_t *st, void *context);
void proctable_on_forget(proctable_t *t, proc_forget_fn fn, void *context);

/*
 * One tick: proctable_begin(), then proctable_see() for every process there is, then
 * proctable_end(), which forgets the processes that were not seen.
 */
void proctable_begin(proctable_t *t);
void proctable_end(proctable_t *t);

/*
 * Finds the state of a process, or creates it filled with zeros; *is_new tells which. Returns NULL
 * (logged) if there is no memory. The address stays valid until the process is forgotten.
 */
proc_state_t *proctable_see(proctable_t *t, pid_t pid, unsigned long long starttime, bool *is_new);

/* The process that had this PID in the last tick, or NULL. */
proc_state_t *proctable_find(proctable_t *t, pid_t pid);

/* Walks over all processes, in no particular order: start with *pos = 0; NULL at the end. */
proc_state_t *proctable_next(proctable_t *t, size_t *pos);

size_t proctable_count(const proctable_t *t);

#endif /* HR_PROCTABLE_H */
