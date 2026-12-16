/*
 * daemon/main.c: headroomd entry point: the options, the configuration file, and --dump, which
 * prints one snapshot of all processes and exits. The daemon that keeps running is in engine.c.
 */
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "classifier.h"
#include "config.h"
#include "engine.h"
#include "ipc.h"
#include "log.h"
#include "sampler.h"
#include "util.h"

#define HR_VERSION "0.5.0 (phase 5: threads and IPC)"

typedef struct {
    bool dump, json, dry_run, verbose, restore, no_cgroup, reserve_core;
    int period_ms, fg_pid; /* 0: not given */
    const char *config;
} options_t;

/* ---- configuration ---- */

/* The configuration that belongs to this build: ../config/headroom.conf next to the program. */
static const char *default_config_path(void)
{
    static char path[4096];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    path[n > 0 ? n : 0] = '\0';
    for (int i = 0; i < 2; i++) { /* cut off the program, then its directory */
        char *slash = strrchr(path, '/');
        if (slash == NULL)
            return NULL;
        *slash = '\0';
    }
    const char name[] = "/config/headroom.conf";
    if (strlen(path) + sizeof(name) > sizeof(path))
        return NULL;
    strcat(path, name);
    return access(path, F_OK) == 0 ? path : NULL;
}

static bool load_config(const options_t *opt, config_t *cfg)
{
    const char *path = opt->config != NULL ? opt->config : default_config_path();
    if (!config_defaults(cfg))
        return false;
    if (path == NULL) {
        log_info("no configuration file found, using the built-in settings");
    } else if (!config_read(cfg, path)) {
        config_free(cfg);
        return false;
    }
    if (opt->period_ms > 0)
        cfg->period_ms = opt->period_ms;
    if (opt->reserve_core)
        cfg->reserve_core = 1;
    return true;
}

/* ---- one snapshot (--dump) ---- */

/* Behaviour only shows between two samples, so it takes two. */
static int print_snapshot(const options_t *opt, sampler_t *sampler, classifier_t *classifier,
                          int period_ms)
{
    snapshot_t before = {0}, now = {0};
    struct timespec deadline;
    int status = 1;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    if (sampler_sample(sampler, &before) == 0 &&
        classifier_tick(classifier, &before, opt->fg_pid) &&
        sampler_wait(&deadline, period_ms) == 0 && sampler_sample(sampler, &now) == 0 &&
        classifier_tick(classifier, &now, opt->fg_pid)) {
        proctable_t *table = classifier_table(classifier);
        if (opt->json)
            ipc_write_json(stdout, &before, &now, table);
        else
            ipc_write_table(stdout, &before, &now, table);
        if (fflush(stdout) == 0 && !ferror(stdout))
            status = 0;
        else
            log_error(errno, 0, "cannot write to stdout");
    }
    snapshot_free(&before);
    snapshot_free(&now);
    return status;
}

/* Prints all processes with their classes. */
static int dump(const options_t *opt, const config_t *cfg)
{
    int status = 1;
    sampler_t *sampler = sampler_new("/proc", cfg->period_ms, NULL);
    classifier_t *classifier = classifier_new(cfg, getpid());
    if (sampler != NULL && classifier != NULL)
        status = print_snapshot(opt, sampler, classifier, cfg->period_ms);
    classifier_free(classifier);
    sampler_free(sampler);
    return status;
}

/* ---- options ---- */

static void usage(FILE *out)
{
    fprintf(out,
            "usage: headroomd [options]       adjust priorities until Ctrl+C\n"
            "       headroomd --dry-run       the same, but only report what it would do\n"
            "       headroomd --dump          print all processes with their classes and exit\n"
            "       headroomd --restore       undo the changes of a headroomd that was killed\n"
            "  --fg PID        treat this process as the one in the foreground\n"
            "  --verbose       report every change of a class or a priority\n"
            "  --no-cgroup     do not use a CPU cgroup for background work\n"
            "  --reserve-core  keep background work off the CPU of the foreground app\n"
            "  --period-ms N   time between two samples, instead of the configured one\n"
            "  --config PATH   configuration file (config/headroom.conf of this build)\n"
            "  --json          write one line of JSON per sample to stdout and read commands\n"
            "                  from stdin; with --dump: one line of JSON instead of a table\n"
            "  --version, --help\n");
}

/* Returns the exit status, or -1 to go on. */
static int parse_options(int argc, char **argv, options_t *opt)
{
    static const struct option options[] = {{"dump", no_argument, NULL, 'd'},
                                            {"json", no_argument, NULL, 'j'},
                                            {"dry-run", no_argument, NULL, 'n'},
                                            {"verbose", no_argument, NULL, 'v'},
                                            {"fg", required_argument, NULL, 'f'},
                                            {"period-ms", required_argument, NULL, 'p'},
                                            {"config", required_argument, NULL, 'c'},
                                            {"version", no_argument, NULL, 'V'},
                                            {"help", no_argument, NULL, 'h'},
                                            {"restore", no_argument, NULL, 'r'},
                                            {"no-cgroup", no_argument, NULL, 'g'},
                                            {"reserve-core", no_argument, NULL, 'k'},
                                            {NULL, 0, NULL, 0}};
    bool ok = true;
    int c;
    while (ok && (c = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (c) {
        case 'd':
            opt->dump = true;
            break;
        case 'j':
            opt->json = true;
            break;
        case 'n':
            opt->dry_run = true;
            break;
        case 'v':
            opt->verbose = true;
            break;
        case 'f':
            ok = parse_int(optarg, 1, 1 << 22, &opt->fg_pid);
            break;
        case 'p':
            ok = parse_int(optarg, MIN_PERIOD_MS, MAX_PERIOD_MS, &opt->period_ms);
            break;
        case 'c':
            opt->config = optarg;
            break;
        case 'r':
            opt->restore = true;
            break;
        case 'g':
            opt->no_cgroup = true;
            break;
        case 'k':
            opt->reserve_core = true;
            break;
        case 'V':
            printf("headroomd %s\n", HR_VERSION);
            return 0;
        case 'h':
            usage(stdout);
            return 0;
        default:
            ok = false;
        }
    }
    if (ok && optind == argc && opt->dump + opt->dry_run + opt->restore <= 1)
        return -1;
    usage(stderr);
    return 2;
}

int main(int argc, char **argv)
{
    options_t opt = {0};
    config_t cfg;
    int status = parse_options(argc, argv, &opt);
    if (status >= 0)
        return status;
    if (!load_config(&opt, &cfg))
        return 1;
    const engine_options_t how = {.dry_run = opt.dry_run,
                                  .verbose = opt.verbose,
                                  .no_cgroup = opt.no_cgroup,
                                  .json = opt.json,
                                  .fg_pid = opt.fg_pid};
    if (opt.dump)
        status = dump(&opt, &cfg);
    else if (opt.restore)
        status = engine_restore(&cfg);
    else
        status = engine_run(&cfg, &how);
    config_free(&cfg);
    return status;
}
