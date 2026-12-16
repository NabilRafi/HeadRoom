/*
 * daemon/config.h: the settings in config/headroom.conf (key = value).
 * Thresholds and process lists live there, not in the code. Every setting has a built-in default,
 * so the daemon also works without the file.
 */
#ifndef HR_CONFIG_H
#define HR_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

/* The time between two samples */
#define MIN_PERIOD_MS 10
#define MAX_PERIOD_MS 10000

/* A list of process-name patterns as in the shell: "pipewire*" matches pipewire and pipewire-pulse.
 */
typedef struct {
    char **pattern;
    size_t n;
} name_list_t;

typedef struct {
    int period_ms;

    /* Classes (SPEC F2) */
    double alpha;               /* Ch5: weight of the newest CPU burst in the exponential average */
    double batch_runnable_pct;  /* BATCH if it wants more of a CPU than this, ... */
    double batch_burst_ms;      /* ... its predicted burst is longer than this ... */
    double batch_max_vol_ratio; /* ... and fewer of its switches than this are voluntary */
    double io_d_state_pct;
    double idle_cpu_pct, idle_after_s;
    int confirm_samples;

    /* Spawners (SPEC F2) */
    int spawner_credits;
    double spawner_window_s;

    /* What the classes get (SPEC F4) */
    int fg_nice, batch_nice; /* added to the nice value that a process has itself */
    int batch_policy;        /* 1: SCHED_BATCH */
    int batch_weight;        /* cpu.weight of the cgroup for batch jobs */
    int reserve_core;        /* 1: batch jobs stay off the CPU of the foreground app */

    name_list_t deny, spawner_never;
} config_t;

/* The built-in defaults. Returns false (logged) if there is no memory. */
bool config_defaults(config_t *cfg);

/*
 * Reads a file on top of what *cfg holds already. Returns false if it cannot be read or contains a
 * mistake; every mistake is logged with its line number. *cfg must then not be used.
 */
bool config_read(config_t *cfg, const char *path);

void config_free(config_t *cfg);

/* Does a process name match one of the patterns? */
bool name_list_has(const name_list_t *list, const char *name);

#endif /* HR_CONFIG_H */
