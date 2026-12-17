/*
 * tools/latprobe.c: how long does an interactive program wait for the CPU? (SPEC F7)
 *
 * The probe behaves like an app that draws frames: it wakes up every 5 ms, computes for 0.5 ms and
 * sleeps again. For every frame it records, in microseconds:
 *   lateness  wake-up time minus planned time: how late the timer was, plus the wait for a CPU;
 *   runq      the wait for a CPU alone (Ch5: waiting time in the ready queue), as counted by the
 *             kernel. Only this part depends on the scheduler;
 *   response  end of the work minus planned time (Ch5: response time).
 *
 * It has no other threads, so the per-process counters in /proc describe it exactly.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "log.h"
#include "procparse.h"
#include "util.h"

#define NS_PER_S 1000000000LL
#define LIVE_EVERY_US 200000 /* with --live, frames are shown about this often ... */
#define LIVE_MAX_FRAMES 64   /* ... and at most so many at once: they must fit into PIPE_BUF */

typedef struct {
    double t; /* planned wake-up, CLOCK_MONOTONIC in seconds */
    float lateness, runq, response;
} frame_t;

typedef struct {
    int period_us, work_us, duration_s, warmup_s;
    bool lock_memory, live;
    const char *out;
} options_t;

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static long long now_ns(clockid_t clk)
{
    struct timespec t;
    clock_gettime(clk, &t); /* cannot fail for the clocks used here */
    return t.tv_sec * NS_PER_S + t.tv_nsec;
}

/* Computes until this thread has used ns of CPU time. Time spent waiting for a CPU is not work. */
static void work(long long ns)
{
    static volatile unsigned sink;
    unsigned x = sink;
    long long end = now_ns(CLOCK_THREAD_CPUTIME_ID) + ns;
    while (now_ns(CLOCK_THREAD_CPUTIME_ID) < end)
        for (int i = 0; i < 5000; i++)
            x = x * 1664525U + 1013904223U;
    sink = x;
}

/* Total time this thread has waited in a run queue, from /proc/self/schedstat. */
static unsigned long long run_queue_wait_ns(int fd)
{
    char text[128];
    unsigned long long run, wait = 0, slices;
    ssize_t n = pread(fd, text, sizeof(text) - 1, 0);
    if (n <= 0)
        return 0;
    text[n] = '\0';
    return procparse_schedstat(text, &run, &wait, &slices) == 0 ? wait : 0;
}

/* Sleeps until t, or not at all if that has passed. Returns false if a signal arrived. */
static bool sleep_until(long long t)
{
    /* Asking the kernel to wake us in the past still costs a timer interrupt, which can take
     * milliseconds in a virtual machine. An app that is late does not sleep either. */
    if (now_ns(CLOCK_MONOTONIC) >= t)
        return !stop;
    struct timespec ts = {t / NS_PER_S, t % NS_PER_S};
    return clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == 0;
}

/* One line of CSV. Returns its length. */
static int frame_to_text(char *text, size_t size, const frame_t *f)
{
    return snprintf(text, size, "%.6f,%.1f,%.1f,%.1f\n", f->t, (double)f->lateness, (double)f->runq,
                    (double)f->response);
}

/*
 * --live: shows n frames to the GUI, in one write() that takes a few microseconds. stdout does not
 * block: if nobody reads, the frames are left out. A probe that waits for its reader would measure
 * the reader.
 */
static void show_frames(const frame_t *frames, size_t n)
{
    char text[4096]; /* PIPE_BUF: a write of this size is done completely or not at all */
    size_t len = 0;
    for (size_t i = 0; i < n && len + 64 < sizeof(text); i++)
        len += (size_t)frame_to_text(text + len, sizeof(text) - len, &frames[i]);
    if (write(STDOUT_FILENO, text, len) < 0 && errno != EAGAIN)
        stop = 1; /* the GUI is gone */
}

/*
 * Runs the probe and returns the number of frames recorded.
 *
 * Frames keep to the plan made at the start: if one is late, the next ones are still measured
 * against their own planned times. Leaving out the frames that were missed during a long delay
 * would hide exactly the delays we are looking for.
 */
static size_t probe(const options_t *opt, int schedstat, frame_t *frames, size_t n)
{
    long long period = opt->period_us * 1000LL;
    long long planned = now_ns(CLOCK_MONOTONIC) + period;
    unsigned long long waited = run_queue_wait_ns(schedstat);
    size_t i = 0, shown = 0, batch = (size_t)(LIVE_EVERY_US / opt->period_us);
    batch = batch < 1 ? 1 : batch > LIVE_MAX_FRAMES ? LIVE_MAX_FRAMES : batch;
    for (; i < n && sleep_until(planned); i++, planned += period) {
        long long woke = now_ns(CLOCK_MONOTONIC);
        unsigned long long waited_now = run_queue_wait_ns(schedstat);
        work(opt->work_us * 1000LL);
        frames[i] = (frame_t){.t = (double)planned / 1e9,
                              .lateness = (float)(woke - planned) / 1e3F,
                              .runq = (float)(waited_now - waited) / 1e3F,
                              .response = (float)(now_ns(CLOCK_MONOTONIC) - planned) / 1e3F};
        waited = waited_now;
        if (opt->live && i + 1 - shown == batch) {
            show_frames(frames + shown, batch);
            shown += batch;
        }
    }
    return i;
}

static bool write_csv(const char *path, const frame_t *frames, size_t n)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        log_error(errno, 0, "cannot write %s", path);
        return false;
    }
    fputs("t_s,lateness_us,runq_us,response_us\n", f);
    for (size_t i = 0; i < n; i++) {
        char line[128];
        frame_to_text(line, sizeof(line), &frames[i]);
        fputs(line, f);
    }
    bool ok = !ferror(f);
    if (fclose(f) != 0 || !ok) {
        log_error(errno, 0, "cannot write %s", path);
        return false;
    }
    return true;
}

static int by_value(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* Prints the median, p95, p99 and p99.9 (nearest rank) and the maximum. Sorts v. */
static void print_row(const char *name, float *v, size_t n)
{
    static const double ranks[] = {0.5, 0.95, 0.99, 0.999};
    qsort(v, n, sizeof(*v), by_value);
    printf("%-12s", name);
    for (size_t i = 0; i < sizeof(ranks) / sizeof(ranks[0]); i++) {
        size_t rank = (size_t)(ranks[i] * (double)n);
        printf(" %10.1f", (double)v[rank < n ? rank : n - 1]);
    }
    printf(" %10.1f\n", (double)v[n - 1]);
}

static bool print_summary(const options_t *opt, const frame_t *frames, size_t n)
{
    float *v = malloc(n * sizeof(*v));
    if (v == NULL) {
        log_error(errno, 0, "no memory for the summary");
        return false;
    }
    size_t missed = 0;
    for (size_t i = 0; i < n; i++)
        missed += frames[i].lateness > (float)opt->period_us;
    printf("%zu frames, %d us apart, %d us of work each; %zu (%.2f%%) more than one period late\n",
           n, opt->period_us, opt->work_us, missed, 100.0 * (double)missed / (double)n);
    printf("%-12s %10s %10s %10s %10s %10s\n", "us", "p50", "p95", "p99", "p99.9", "max");
    for (size_t i = 0; i < n; i++)
        v[i] = frames[i].lateness;
    print_row("lateness", v, n);
    for (size_t i = 0; i < n; i++)
        v[i] = frames[i].runq;
    print_row("runq", v, n);
    for (size_t i = 0; i < n; i++)
        v[i] = frames[i].response;
    print_row("response", v, n);
    free(v);
    return true;
}

static int run(const options_t *opt)
{
    size_t warmup = (size_t)(opt->warmup_s * 1000000LL / opt->period_us);
    size_t n = warmup + (size_t)(opt->duration_s * 1000000LL / opt->period_us);
    /* Touched now, so that no page fault happens while we measure; written only at the end. */
    frame_t *frames = malloc(n * sizeof(*frames));
    int schedstat = open("/proc/self/schedstat", O_RDONLY | O_CLOEXEC);
    if (frames == NULL || schedstat < 0) {
        log_error(errno, 0, "cannot start the probe");
        free(frames);
        return 1;
    }
    memset(frames, 0, n * sizeof(*frames));
    if (opt->lock_memory && mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        log_error(errno, 0, "cannot lock the memory, going on without");
    int flags = fcntl(STDOUT_FILENO, F_GETFL);
    if (opt->live && (flags < 0 || fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK) != 0))
        log_error(errno, 0, "stdout may block");

    size_t got = probe(opt, schedstat, frames, n);
    close(schedstat);
    if (opt->live && flags >= 0)
        (void)fcntl(STDOUT_FILENO, F_SETFL, flags); /* a terminal would keep it after our end */
    bool ok = opt->out == NULL || write_csv(opt->out, frames, got);
    if (opt->live)
        ; /* the reader has got the frames, so it needs no summary */
    else if (got > warmup)
        ok = print_summary(opt, frames + warmup, got - warmup) && ok;
    else
        puts("stopped before the end of the warm-up: no summary");
    free(frames);
    return ok ? 0 : 1;
}

static void usage(FILE *out)
{
    fprintf(
        out,
        "usage: latprobe [--period-us N] [--work-us N] [--duration S] [--warmup S] [--mlock]\n"
        "                [--out FILE.csv] [--live]\n"
        "  --period-us  time between two frames (5000)\n"
        "  --work-us    CPU time per frame (500)\n"
        "  --duration   length of the measurement in seconds (60)\n"
        "  --warmup     seconds before it that are left out of the summary (0)\n"
        "  --mlock      lock the probe's memory\n"
        "  --out        write every frame, warm-up included, to this file\n"
        "  --live       also write the frames to stdout while the probe runs, without a summary\n");
}

/* Returns the exit status, or -1 to go on. */
static int parse_options(int argc, char **argv, options_t *opt)
{
    static const struct option options[] = {{"period-us", required_argument, NULL, 'p'},
                                            {"work-us", required_argument, NULL, 'w'},
                                            {"duration", required_argument, NULL, 'd'},
                                            {"warmup", required_argument, NULL, 'u'},
                                            {"mlock", no_argument, NULL, 'm'},
                                            {"out", required_argument, NULL, 'o'},
                                            {"live", no_argument, NULL, 'l'},
                                            {"help", no_argument, NULL, 'h'},
                                            {NULL, 0, NULL, 0}};
    bool ok = true;
    int c;
    while (ok && (c = getopt_long(argc, argv, "", options, NULL)) != -1) {
        if (c == 'p')
            ok = parse_int(optarg, 100, 1000000, &opt->period_us);
        else if (c == 'w')
            ok = parse_int(optarg, 0, 1000000, &opt->work_us);
        else if (c == 'd')
            ok = parse_int(optarg, 1, 86400, &opt->duration_s);
        else if (c == 'u')
            ok = parse_int(optarg, 0, 3600, &opt->warmup_s);
        else if (c == 'm')
            opt->lock_memory = true;
        else if (c == 'l')
            opt->live = true;
        else if (c == 'o')
            opt->out = optarg;
        else if (c == 'h') {
            usage(stdout);
            return 0;
        } else
            ok = false;
    }
    if (ok && optind == argc)
        return -1;
    usage(stderr);
    return 2;
}

int main(int argc, char **argv)
{
    options_t opt = {.period_us = 5000, .work_us = 500, .duration_s = 60};
    int status = parse_options(argc, argv, &opt);
    if (status >= 0)
        return status;
    /* Ctrl+C or kill: stop early, but still write what has been measured. */
    struct sigaction action = {.sa_handler = on_signal};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) != 0 || sigaction(SIGTERM, &action, NULL) != 0)
        log_error(errno, 0, "cannot catch signals");
    /* A reader that goes away must not cost us the CSV file. */
    action.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &action, NULL) != 0)
        log_error(errno, 0, "cannot ignore SIGPIPE");
    return run(&opt);
}
