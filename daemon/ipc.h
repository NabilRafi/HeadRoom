/*
 * daemon/ipc.h: what the daemon prints on stdout (SPEC F6).
 *
 * So far: one snapshot with classes, as a table for people or as one line of JSON for programs
 * (--dump). The JSON line per sample and the line commands on stdin come in Phase 5.
 */
#ifndef HR_IPC_H
#define HR_IPC_H

#include <stdio.h>

#include "hr_types.h"
#include "proctable.h"

/* Name of a scheduling policy (field 41 of /proc/[pid]/stat), e.g. "OTHER" or "BATCH". */
const char *ipc_policy_name(int policy);

/*
 * Both print the snapshot *now with the classes in table. *before is an earlier snapshot, needed
 * for the load of the CPUs. The counters are totals since the start of each process, over all its
 * threads.
 */
void ipc_write_table(FILE *out, const snapshot_t *before, const snapshot_t *now,
                     proctable_t *table);
void ipc_write_json(FILE *out, const snapshot_t *before, const snapshot_t *now, proctable_t *table);

#endif /* HR_IPC_H */
