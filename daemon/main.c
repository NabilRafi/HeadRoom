/*
 * daemon/main.c: headroomd entry point.
 *
 * Samples all processes every period, classifies them and gives each the priority that fits. When
 * it ends, every process gets its own settings back. Still to come: the threads and the JSON stream
 * for the GUI (Phase 5).
 */
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "classifier.h"
#include "config.h"
#include "ipc.h"
#include "log.h"
#include "policy.h"
#include "sampler.h"
#include "schedctl.h"
#include "util.h"

#define HR_VERSION "0.4.0 (phase 4: policy engine)"

typedef struct {
    bool dump, json, dry_run, verbose, restore, no_cgroup, reserve_core;
    int period_ms, fg_pid; /* 0: not given */
    const char *config;
} options_t;

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

/*
 * Ctrl+C, Ctrl+\, kill, or the terminal has been closed: leave the main loop, then clean up there.
 * SIGPIPE means that nobody reads the log any more, as in "headroomd --verbose 2>&1 | head". That
 * must not end the daemon, because it would not clean up.
 */
static bool catch_signals(const options_t *opt)
{
    static const int ending[] = {SIGINT, SIGQUIT, SIGTERM, SIGHUP};
    struct sigaction action = {.sa_handler = on_signal}, ignore = {.sa_handler = SIG_IGN};
    sigemptyset(&action.sa_mask);
    sigemptyset(&ignore.sa_mask);
    bool ok = opt->dump || sigaction(SIGPIPE, &ignore, NULL) == 0;
    for (size_t i = 0; ok && i < sizeof(ending) / sizeof(ending[0]); i++)
        ok = sigaction(ending[i], &action, NULL) == 0;
    if (!ok)
        log_error(errno, 0, "cannot catch signals");
    return ok;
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
    if (opt->reserve_core)
        cfg->reserve_core = 1;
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

/* What the daemon itself has cost: its CPU time as a share of one CPU. */
static void report_cost(double seconds)
{
    struct rusage used;
    if (getrusage(RUSAGE_SELF, &used) != 0) {
        log_error(errno, 0, "cannot read the CPU time of the daemon");
        return;
    }
    double cpu = (double)(used.ru_utime.tv_sec + used.ru_stime.tv_sec) +
                 (double)(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1e6;
    log_info("ran for %.1f s, used %.2f%% of one CPU, made %lu system calls to change priorities",
             seconds, 100 * cpu / seconds, schedctl_count());
}

/*
 * Takes back everything. Processes that were forked in the meantime show up in the next samples, so
 * this goes on until three in a row have brought nothing new.
 */
static void take_back(sampler_t *sampler, classifier_t *classifier, policy_t *policy,
                      snapshot_t *snap)
{
    size_t changed = policy_changed(policy);
    policy_tick(policy, snap, 0, false);
    for (int round = 0, quiet = 0; round < 20 && quiet < 3; round++) {
        bool ok = sampler_sample(sampler, snap) == 0 && classifier_tick(classifier, snap, 0);
        policy_tick(policy, snap, 0, false);
        quiet = ok && policy_changed(policy) == 0 ? quiet + 1 : 0;
    }
    if (changed > 0)
        log_info("gave %zu processes their own settings back", changed - policy_changed(policy));
}

static void say_hello(const options_t *opt, const policy_t *policy)
{
    const char *mode = policy_full_mode(policy)
                           ? "full mode"
                           : "user mode: can only lower the priority of your own processes, and "
                             "cannot raise it again";
    log_info("%s%s; Ctrl+C ends it", mode, opt->dry_run ? "; dry run: nothing is changed" : "");
}

/* Classifies every period and adjusts the priorities, until a signal arrives. */
static int run(const options_t *opt, const config_t *cfg, sampler_t *sampler,
               classifier_t *classifier)
{
    policy_options_t how = {.dry_run = opt->dry_run,
                            .verbose = opt->verbose,
                            .no_cgroup = opt->no_cgroup,
                            .reserve_core = cfg->reserve_core != 0};
    policy_t *policy = policy_new(cfg, &how, classifier_table(classifier));
    if (policy == NULL)
        return 1;
    say_hello(opt, policy);
    snapshot_t snap = {0};
    struct timespec deadline;
    double start = now_s(CLOCK_MONOTONIC);
    int err = 0;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    while (!stop && err == 0) {
        if (sampler_sample(sampler, &snap) == 0 &&
            classifier_tick(classifier, &snap, opt->fg_pid)) {
            if (opt->verbose)
                log_changes(classifier_table(classifier), now_s(CLOCK_MONOTONIC) - start);
            policy_tick(policy, &snap, opt->fg_pid, true);
        }
        err = sampler_wait(&deadline, cfg->period_ms);
        if (err == EINTR)
            err = 0; /* a signal has cut the wait short, and perhaps set stop */
    }
    if (err != 0)
        log_error(err, 0, "cannot wait for the next sample");
    report_cost(now_s(CLOCK_MONOTONIC) - start);
    take_back(sampler, classifier, policy, &snap);
    int status = err == 0 && policy_changed(policy) == 0 ? 0 : 1;
    policy_free(policy);
    snapshot_free(&snap);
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
            "  --json          with --dump: one line of JSON instead of a table\n"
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
            ok = parse_int(optarg, 10, 10000, &opt->period_ms);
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

/* Everything but --restore needs a sampler and a classifier. */
static int dump_or_run(const options_t *opt, const config_t *cfg)
{
    int status = 1;
    sampler_t *sampler = sampler_new("/proc", cfg->period_ms, NULL);
    classifier_t *classifier = classifier_new(cfg, getpid());
    if (sampler != NULL && classifier != NULL)
        status = opt->dump ? dump(opt, sampler, classifier, cfg->period_ms)
                           : run(opt, cfg, sampler, classifier);
    classifier_free(classifier);
    sampler_free(sampler);
    return status;
}

int main(int argc, char **argv)
{
    options_t opt = {0};
    config_t cfg;
    int status = parse_options(argc, argv, &opt);
    if (status >= 0)
        return status;
    if (!catch_signals(&opt) || !load_config(&opt, &cfg))
        return 1;
    if (opt.restore)
        status = policy_restore(&cfg) ? 0 : 1;
    else
        status = dump_or_run(&opt, &cfg);
    config_free(&cfg);
    return status;
}
