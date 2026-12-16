/*
 * daemon/main.c: headroomd entry point.
 *
 * So far: --dump (one table of all processes with their classes) and --dry-run (classifies
 * continuously, changes nothing). The policy engine arrives in Phase 4, the threads and the JSON
 * stream for the GUI in Phase 5.
 */
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "classifier.h"
#include "config.h"
#include "ipc.h"
#include "log.h"
#include "sampler.h"
#include "util.h"

#define HR_VERSION "0.3.0 (phase 3: classifier)"

typedef struct {
    bool dump, json, dry_run, verbose;
    int period_ms, fg_pid; /* 0: not given */
    const char *config;
} options_t;

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

/* Ctrl+C, kill, or the terminal has been closed: leave the main loop, then clean up there. */
static bool catch_signals(void)
{
    struct sigaction action = {.sa_handler = on_signal};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) == 0 && sigaction(SIGTERM, &action, NULL) == 0 &&
        sigaction(SIGHUP, &action, NULL) == 0)
        return true;
    log_error(errno, 0, "cannot catch signals");
    return false;
}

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
    return true;
}

/* ---- what the program does ---- */

/* Prints all processes with their classes. Behaviour only shows between two samples. */
static int dump(const options_t *opt, sampler_t *sampler, classifier_t *classifier, int period_ms)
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

/* --verbose: says which processes have got another class in this tick, and why. */
static void log_changes(proctable_t *table, double uptime_s)
{
    const proc_state_t *st;
    for (size_t pos = 0; (st = proctable_next(table, &pos)) != NULL;)
        if (st->changed)
            log_info("%.1f s: pid %d (%s) %s -> %s: got %.0f%% of a CPU, wanted %.0f%%, burst "
                     "%.2f ms, %.0f%% of switches voluntary",
                     uptime_s, (int)st->last.pid, st->last.comm, class_name(st->prev_cls),
                     class_name(st->cls), st->cpu_share * 100, st->run_share * 100,
                     st->tau_burst_ms, st->vol_ratio * 100);
}

/* Classifies every period until a signal arrives. */
static int run(const options_t *opt, sampler_t *sampler, classifier_t *classifier, int period_ms)
{
    snapshot_t snap = {0};
    struct timespec deadline;
    double start = now_s(CLOCK_MONOTONIC);
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    log_info("dry run: watching, changing nothing; Ctrl+C ends it");
    while (!stop) {
        if (sampler_sample(sampler, &snap) == 0 &&
            classifier_tick(classifier, &snap, opt->fg_pid) && opt->verbose)
            log_changes(classifier_table(classifier), now_s(CLOCK_MONOTONIC) - start);
        sampler_wait(&deadline, period_ms); /* cut short by a signal, which sets stop */
    }
    snapshot_free(&snap);
    return 0;
}

/* ---- options ---- */

static void usage(FILE *out)
{
    fprintf(out, "usage: headroomd --dump [--json] | --dry-run [--verbose]\n"
                 "  --dump          print all processes with their classes and exit\n"
                 "  --json          with --dump: one line of JSON instead of a table\n"
                 "  --dry-run       classify continuously, but change nothing\n"
                 "  --verbose       report every change of a class\n"
                 "  --fg PID        treat this process as the one in the foreground\n"
                 "  --period-ms N   time between two samples, instead of the configured one\n"
                 "  --config PATH   configuration file (config/headroom.conf of this build)\n"
                 "  --version, --help\n"
                 "Changing priorities comes with Phase 4, see docs/PLAN.md.\n");
}

/* Returns the exit status, or -1 to go on. */
static int parse_options(int argc, char **argv, options_t *opt)
{
    static const struct option options[] = {
        {"dump", no_argument, NULL, 'd'},         {"json", no_argument, NULL, 'j'},
        {"dry-run", no_argument, NULL, 'n'},      {"verbose", no_argument, NULL, 'v'},
        {"fg", required_argument, NULL, 'f'},     {"period-ms", required_argument, NULL, 'p'},
        {"config", required_argument, NULL, 'c'}, {"version", no_argument, NULL, 'V'},
        {"help", no_argument, NULL, 'h'},         {NULL, 0, NULL, 0}};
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
            ok = parse_int(optarg, 10, 10000, &opt->period_ms);
            break;
        case 'c':
            opt->config = optarg;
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
    if (ok && optind == argc && opt->dump != opt->dry_run)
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
    status = 1;
    sampler_t *sampler = sampler_new("/proc", cfg.period_ms, NULL);
    classifier_t *classifier = classifier_new(&cfg, getpid());
    if (sampler != NULL && classifier != NULL && catch_signals())
        status = opt.dump ? dump(&opt, sampler, classifier, cfg.period_ms)
                          : run(&opt, sampler, classifier, cfg.period_ms);
    classifier_free(classifier);
    sampler_free(sampler);
    config_free(&cfg);
    return status;
}
