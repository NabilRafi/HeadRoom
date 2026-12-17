/*
 * daemon/engine.h: the running daemon, made of threads (SPEC F5, ARCHITECTURE section 4).
 *
 *     sampler thread --snapshots--> ring buffer --> policy thread --> stdout (--json)
 *     stdin (--json) --> IPC thread --> atomic variables, read by the other two
 *     main thread: starts them, waits for a signal, stops them, restores all processes
 *
 * Ch4 (threads): reading /proc, changing priorities and waiting for commands go on at the same
 * time, and the threads share the memory of one process. So the sampler keeps its schedule even
 * while the policy thread is busy, and a command is accepted at any time.
 * Ch6 (synchronization): the ring buffer is the only data that two threads change. Everything else
 * belongs to one thread, or is an atomic variable.
 */
#ifndef HR_ENGINE_H
#define HR_ENGINE_H

#include <stdbool.h>

#include "config.h"

typedef struct {
    bool dry_run, verbose, no_cgroup;
    bool json;     /* a line per sample on stdout, commands on stdin (ipc.h) */
    bool disabled; /* change nothing before the command "enable" */
    int fg_pid;    /* the foreground process, 0: not known */
} engine_options_t;

/*
 * Adjusts the priorities until a signal, the command "quit" or the end of the GUI. Then gives every
 * process its own settings back. Returns the exit status for main().
 */
int engine_run(const config_t *cfg, const engine_options_t *opt);

/* headroomd --restore: undoes what a daemon that was killed has left behind. Signals wait. */
int engine_restore(const config_t *cfg);

#endif /* HR_ENGINE_H */
