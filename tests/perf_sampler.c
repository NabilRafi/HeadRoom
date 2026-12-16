/*
 * tests/perf_sampler.c: what does sampling cost? (SPEC F1: a tick may use 2 ms per 200 ms.)
 *
 *   perf_sampler [--duration S] [--period-ms N] [--pids N] [--hogs N] [--out FILE.csv]
 *
 * Not a test and not part of `make test`: it prints and records measurements.
 *   cold    a new sampler reads every process in full, as when the daemon starts; done 20 times,
 *           because the first time is slower (the kernel has not built its /proc entries yet)
 *   steady  one sampler runs once per period, as in the daemon
 * CPU time is what counts for the daemon's overhead. Wall-clock time also includes waiting while
 * other processes run. --pids starts idle processes until the system has at least N PIDs; --hogs
 * starts N processes that compute all the time, which is when the sampler has the most to read.
 */
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "log.h"
#include "sampler.h"

#define COLD_RUNS 20

typedef struct {
    double wall_us, cpu_us;
} cost_t;

static double us(clockid_t clk)
{
    struct timespec t;
    clock_gettime(clk, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

/* Takes one snapshot, measures it and writes a CSV line. *s = NULL: creating it counts too. */
static cost_t measure(sampler_t **s, snapshot_t *snap, FILE *csv, const char *phase, int tick)
{
    double wall = us(CLOCK_MONOTONIC), cpu = us(CLOCK_THREAD_CPUTIME_ID);
    if (*s == NULL)
        *s = sampler_new("/proc", 200, NULL);
    if (*s == NULL || sampler_sample(*s, snap) != 0)
        exit(1);
    cost_t c = {us(CLOCK_MONOTONIC) - wall, us(CLOCK_THREAD_CPUTIME_ID) - cpu};
    if (csv != NULL)
        fprintf(csv, "%s,%d,%.1f,%.1f,%zu,%zu,%zu\n", phase, tick, c.wall_us, c.cpu_us,
                snap->n_procs, snap->n_kthreads, snap->n_detailed);
    return c;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void summarize(const char *what, double *v, int n)
{
    double sum = 0;
    for (int i = 0; i < n; i++)
        sum += v[i];
    qsort(v, (size_t)n, sizeof(*v), by_value);
    printf("  %-10s mean %8.0f us   median %8.0f us   p99 %8.0f us   max %8.0f us\n", what, sum / n,
           v[n / 2], v[(n * 99) / 100], v[n - 1]);
}

/* Starts n processes that sleep or that compute all the time. They die with this process. */
static void add_processes(int n, bool compute)
{
    pid_t parent = getpid();
    for (int i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            log_error(errno, 0, "cannot start more processes");
            exit(1);
        }
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != parent) /* it died before the line above */
                _exit(0);
            for (;;)
                if (!compute)
                    pause();
        }
    }
}

static void run_cold(snapshot_t *snap, FILE *csv)
{
    double wall[COLD_RUNS], cpu[COLD_RUNS];
    for (int i = 0; i < COLD_RUNS; i++) {
        sampler_t *s = NULL;
        cost_t c = measure(&s, snap, csv, "cold", i);
        wall[i] = c.wall_us;
        cpu[i] = c.cpu_us;
        sampler_free(s);
    }
    printf("cold: %d full readings of %zu processes and %zu kernel threads; the first took %.1f ms "
           "(CPU %.1f ms)\n",
           COLD_RUNS, snap->n_procs, snap->n_kthreads, wall[0] / 1e3, cpu[0] / 1e3);
    summarize("wall time", wall, COLD_RUNS);
    summarize("CPU time", cpu, COLD_RUNS);
}

static void run_steady(snapshot_t *snap, FILE *csv, int ticks, int period_ms)
{
    double *wall = calloc((size_t)ticks, sizeof(*wall)), *cpu = calloc((size_t)ticks, sizeof(*cpu));
    sampler_t *s = sampler_new("/proc", period_ms, NULL);
    if (wall == NULL || cpu == NULL || s == NULL || sampler_sample(s, snap) != 0)
        exit(1);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    size_t detailed = 0;
    for (int i = 0; i < ticks; i++) {
        sampler_wait(&deadline, period_ms);
        cost_t c = measure(&s, snap, csv, "steady", i);
        wall[i] = c.wall_us;
        cpu[i] = c.cpu_us;
        detailed += snap->n_detailed;
    }
    double total = 0;
    for (int i = 0; i < ticks; i++)
        total += cpu[i];
    printf("steady: %d ticks of %d ms; on average %.1f of %zu processes read in full\n", ticks,
           period_ms, (double)detailed / ticks, snap->n_procs);
    summarize("wall time", wall, ticks);
    summarize("CPU time", cpu, ticks);
    printf("  that is %.2f%% of one CPU\n", total / ticks / (period_ms * 1e3) * 100);
    sampler_free(s);
    free(wall);
    free(cpu);
}

int main(int argc, char **argv)
{
    static const struct option options[] = {
        {"duration", required_argument, NULL, 'd'}, {"period-ms", required_argument, NULL, 'p'},
        {"pids", required_argument, NULL, 'n'},     {"hogs", required_argument, NULL, 'g'},
        {"out", required_argument, NULL, 'o'},      {NULL, 0, NULL, 0}};
    int duration = 60, period_ms = 200, pids = 0, hogs = 0, opt;
    FILE *csv = NULL;
    while ((opt = getopt_long(argc, argv, "", options, NULL)) != -1) {
        if (opt == 'd')
            duration = atoi(optarg);
        else if (opt == 'p')
            period_ms = atoi(optarg);
        else if (opt == 'n')
            pids = atoi(optarg);
        else if (opt == 'g')
            hogs = atoi(optarg);
        else if (opt == 'o' && (csv = fopen(optarg, "w")) == NULL) {
            log_error(errno, 0, "cannot write %s", optarg);
            return 1;
        } else if (opt == '?')
            return 2;
    }
    if (duration < 1 || period_ms < 1 || optind < argc) {
        fprintf(stderr, "usage: perf_sampler [--duration S] [--period-ms N] [--pids N] [--hogs N] "
                        "[--out FILE.csv]\n");
        return 2;
    }

    snapshot_t snap = {0};
    sampler_t *s = sampler_new("/proc", period_ms, NULL);
    if (s == NULL || sampler_sample(s, &snap) != 0)
        return 1;
    sampler_free(s);
    add_processes(hogs, true);
    add_processes(pids - hogs - (int)(snap.n_procs + snap.n_kthreads), false);

    if (csv != NULL)
        fprintf(csv, "phase,tick,wall_us,cpu_us,procs,kthreads,detailed\n");
    run_cold(&snap, csv);
    run_steady(&snap, csv, duration * 1000 / period_ms, period_ms);
    snapshot_free(&snap);
    if (csv != NULL && fclose(csv) != 0) {
        log_error(errno, 0, "cannot write the CSV file");
        return 1;
    }
    return 0;
}
