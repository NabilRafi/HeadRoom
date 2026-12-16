/*
 * daemon/ipc.h: how the daemon talks to the GUI (SPEC F6, ARCHITECTURE section 6).
 *
 * Ch3 (interprocess communication): two ordinary pipes. The daemon writes one line of JSON per
 * sample to stdout, and reads commands from stdin, one per line.
 *
 * The first two functions are for --dump, which prints one snapshot and exits.
 */
#ifndef HR_IPC_H
#define HR_IPC_H

#include <stdatomic.h>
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

/* ---- commands ---- */

/*
 * What can be changed while the daemon runs. Ch6: the IPC thread writes these and the other threads
 * read them. Each value makes sense without the others, so atomic variables do, without a lock.
 */
typedef struct {
    atomic_bool enabled, dry_run;
    atomic_int fg_pid, period_ms;
} controls_t;

/* Carries out one command. A wrong one is logged. Returns false for "quit". */
bool ipc_command(const char *line, controls_t *c);

/* Carries out the commands that come from fd, until "quit" or the end of the input. */
void ipc_read_commands(int fd, controls_t *c);

/* ---- one line per sample ---- */

/* What a line says about the daemon itself. */
typedef struct {
    bool full_mode, enabled, dry_run;
    int fg_pid, reserved_cpu;
    double overhead_pct;   /* CPU time of the daemon in percent of one CPU; -1: not known yet */
    unsigned long dropped; /* snapshots, because the policy thread was too slow */
    unsigned long changes; /* system calls that have changed the scheduling of a thread */
} status_t;

typedef struct {
    int fd;
    size_t pipe_size;      /* 0: not a pipe */
    unsigned long skipped; /* lines, because nobody reads them */
    snapshot_t load;       /* the latest counters of the CPUs (no processes) */
    char *line;            /* on its way out */
} stream_t;

void stream_open(stream_t *s, int fd);
void stream_close(stream_t *s);

/*
 * Writes one line about the snapshot *now. All processes are in it if the snapshot contains the
 * load of the CPUs, which is the case once a second. In between, only those are that have news.
 * If nobody empties the pipe, the line is skipped: a GUI that hangs must not stop the daemon.
 * Returns 0 or an errno value; EPIPE: the GUI is gone.
 */
int stream_write(stream_t *s, const status_t *status, const snapshot_t *now, proctable_t *table);

#endif /* HR_IPC_H */
