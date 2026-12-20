/*
 * tools/stressgen.c: background load that counts how much work it gets done (SPEC F7).
 *
 * Ch3 (processes): the parent creates every worker with fork(); the child replaces itself with a
 * fresh copy of this program by execve(), sends its result through a pipe (interprocess
 * communication) and is collected with waitpid().
 * Ch5 (CPU scheduling): a cpu worker is CPU-bound: one endless CPU burst, like a compiler or a
 * video encoder. An io worker is I/O-bound: it writes a small block to the disk and waits for it.
 *
 *   --kind cpu    all workers compute
 *   --kind mixed  every second worker does disk I/O
 *
 * The work is the same in every run: it depends only on the seed and the number of the worker. So
 * the units finished per second can be compared between runs.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "log.h"
#include "util.h"

#define MAX_WORKERS 256
#define STEPS_PER_UNIT 200000 /* about 1 ms of computing */
#define CHECK_UNITS 20        /* the checksum covers the first units, which every run finishes */
#define IO_BLOCK 16384        /* bytes written and waited for per I/O unit */
#define IO_FILE_BLOCKS 256    /* the file has 4 MB and is written over and over */
#define DEFAULT_IO_DIR "/var/tmp" /* on the disk, unlike /tmp on some systems */

typedef struct {
    int workers, duration_s, warmup_s, seed;
    bool mixed;
    const char *io_dir;
    const char *worker; /* not NULL: this process is a worker of kind "cpu" or "io" */
} options_t;

/* What a worker reports: one line of text in the pipe. */
typedef struct {
    char kind[4];
    unsigned long long units;
    double seconds;
    unsigned long long checksum;
} result_t;

static volatile sig_atomic_t stop;
static sigset_t stop_signals; /* SIGINT and SIGTERM */

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

/*
 * SIGINT and SIGTERM set `stop`. A worker starts with both blocked (see start_workers()): one that was
 * sent to it before is delivered here, as soon as the handler is in place.
 */
static bool catch_signals(void)
{
    struct sigaction action = {.sa_handler = on_signal}; /* no SA_RESTART: waiting is cut short */
    sigemptyset(&action.sa_mask);
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    if (sigaction(SIGINT, &action, NULL) == 0 && sigaction(SIGTERM, &action, NULL) == 0 &&
        sigprocmask(SIG_UNBLOCK, &stop_signals, NULL) == 0)
        return true;
    log_error(errno, 0, "cannot catch signals");
    return false;
}

/*
 * The parent stops as after Ctrl+C when its own parent dies, even by SIGKILL: a GUI or a benchmark
 * that has crashed leaves no load behind. (Its workers follow it in the same way, see exec_worker().)
 * The kernel sends the signal when the thread that started us ends: GUI, web bridge and benchmark start
 * us from their main thread.
 */
static void stop_with_parent(void)
{
    pid_t parent = getppid();
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0)
        log_error(errno, 0, "cannot follow the parent");
    else if (getppid() != parent) /* it has died in between */
        stop = 1;
}

/* ---- worker ---- */

/* xorshift64 random numbers (G. Marsaglia, "Xorshift RNGs", 2003). */
static uint64_t next_random(uint64_t x)
{
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

static uint64_t cpu_unit(uint64_t x)
{
    for (int i = 0; i < STEPS_PER_UNIT; i++)
        x = next_random(x);
    return x;
}

/* Writes one block and waits until it is on the disk. */
static bool io_unit(int fd, uint64_t x)
{
    char block[IO_BLOCK];
    memset(block, (int)(x & 0xff), sizeof(block));
    off_t at = (off_t)(x % IO_FILE_BLOCKS) * IO_BLOCK;
    return pwrite(fd, block, sizeof(block), at) == (ssize_t)sizeof(block) && fdatasync(fd) == 0;
}

/* A file that has no name any more: it disappears with the worker, however the worker ends. */
static int open_io_file(const char *dir)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/headroom-stressgen-XXXXXX", dir);
    int fd = mkostemp(path, O_CLOEXEC);
    if (fd < 0 || unlink(path) != 0)
        log_error(errno, 0, "cannot create a file in %s", dir);
    return fd;
}

/* Works until the time is up or a signal arrives. Units done during the warm-up do not count. */
static int run_worker(const options_t *opt)
{
    bool io = strcmp(opt->worker, "io") == 0;
    int fd = io ? open_io_file(opt->io_dir) : -1;
    if (io && fd < 0)
        return 1;
    uint64_t x = 0x9E3779B97F4A7C15ULL ^ ((uint64_t)opt->seed << 1 | 1); /* never 0 */
    unsigned long long units = 0, checksum = 0;
    double start = now_s(CLOCK_MONOTONIC) + opt->warmup_s, now = start;
    for (unsigned long n = 1; !stop; n++) {
        if (io && !io_unit(fd, x)) {
            log_error(errno, 0, "disk I/O failed");
            return 1;
        }
        x = io ? next_random(x) : cpu_unit(x);
        if (n == CHECK_UNITS)
            checksum = x;
        now = now_s(CLOCK_MONOTONIC);
        if (now >= start)
            units++;
        if (opt->duration_s > 0 && now >= start + opt->duration_s)
            break;
    }
    double seconds = now > start ? now - start : 0;
    printf("%s %llu %.6f %llu\n", opt->worker, units, seconds, checksum);
    return fflush(stdout) == 0 ? 0 : 1;
}

/* ---- parent ---- */

/* Becomes worker number i; its standard output is the pipe. Does not return. */
static void exec_worker(const options_t *opt, int i, int pipe_fd, pid_t parent)
{
    char self[4096], warmup[16], duration[16], seed[16];
    /* The real path, not /proc/self/exe itself: the kernel names a process after the path. */
    ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
    self[len > 0 ? len : 0] = '\0';
    snprintf(warmup, sizeof(warmup), "%d", opt->warmup_s);
    snprintf(duration, sizeof(duration), "%d", opt->duration_s);
    snprintf(seed, sizeof(seed), "%d", opt->seed + i);
    const char *kind = opt->mixed && i % 2 == 1 ? "io" : "cpu";
    const char *const args[] = {"stressgen", "--worker", kind,        "--seed",
                                seed,        "--warmup", warmup,      "--duration",
                                duration,    "--io-dir", opt->io_dir, NULL};
    /* If the parent dies, even by SIGKILL, no worker stays behind: also if it has just died. */
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || dup2(pipe_fd, STDOUT_FILENO) < 0)
        log_error(errno, 0, "cannot set up a worker");
    else if (getppid() != parent)
        _exit(1);
    else
        execv(self, (char *const *)args); /* execve() with our environment */
    log_error(errno, 0, "cannot start a worker");
    _exit(127);
}

/*
 * Starts the workers. Returns how many there are; *pipe_fd is where their results arrive.
 * SIGINT and SIGTERM stay blocked from here on; *unblocked is the signal mask without them. A worker
 * gets them blocked as well: one that came between fork() and execve() would run the handler of this
 * program, execve() would forget that, and the worker would never stop. Blocked, the signal waits until
 * the new program can handle it (catch_signals()). The parent waits for them in collect().
 */
static int start_workers(const options_t *opt, pid_t *pids, int *pipe_fd, sigset_t *unblocked)
{
    int ends[2], n = 0;
    pid_t self = getpid();
    if (sigprocmask(SIG_BLOCK, &stop_signals, unblocked) != 0) {
        log_error(errno, 0, "cannot block signals");
        return 0;
    }
    if (pipe2(ends, O_CLOEXEC) != 0) {
        log_error(errno, 0, "cannot create a pipe");
        return 0;
    }
    for (; n < opt->workers && !stop; n++) {
        pids[n] = fork();
        if (pids[n] == 0)
            exec_worker(opt, n, ends[1], self);
        if (pids[n] < 0) {
            log_error(errno, 0, "cannot start worker %d", n);
            break;
        }
    }
    close(ends[1]); /* the pipe ends when the last worker has closed its side */
    *pipe_fd = ends[0];
    return n;
}

static void stop_workers(const pid_t *pids, int n)
{
    for (int i = 0; i < n; i++)
        if (kill(pids[i], SIGTERM) != 0 && errno != ESRCH)
            log_error(errno, pids[i], "cannot stop a worker");
}

/*
 * Reads the results until every worker has closed the pipe. A line is far shorter than PIPE_BUF, so
 * lines of different workers never mix. When we are told to stop, so are the workers.
 * Ch6, a lost wakeup: a signal between the test of `stop` and a read() that blocks would be seen only
 * after the read, and the read waits for the workers, which would wait for us. So the signals stay
 * blocked while we test, and ppoll() unblocks them and waits in one atomic step: a signal that came in
 * between is delivered at once and ends the wait.
 */
static int collect(int fd, const pid_t *pids, int n, result_t *results, const sigset_t *unblocked)
{
    char text[MAX_WORKERS * 96];
    size_t len = 0;
    bool told = false;
    for (;;) {
        if (stop && !told) {
            stop_workers(pids, n);
            told = true;
        }
        struct pollfd pipe_end = {.fd = fd, .events = POLLIN};
        if (ppoll(&pipe_end, 1, NULL, unblocked) < 0) {
            if (errno == EINTR)
                continue; /* a signal: see above */
            log_error(errno, 0, "cannot wait for the results");
            break;
        }
        ssize_t got = read(fd, text + len, sizeof(text) - 1 - len);
        if (got == 0)
            break;
        if (got < 0 && errno != EINTR) {
            log_error(errno, 0, "cannot read the results");
            break;
        }
        len += got > 0 ? (size_t)got : 0;
    }
    text[len] = '\0';
    int count = 0;
    for (char *line = strtok(text, "\n"); line != NULL && count < n; line = strtok(NULL, "\n")) {
        result_t *r = &results[count];
        if (sscanf(line, "%3s %llu %lf %llu", r->kind, &r->units, &r->seconds, &r->checksum) == 4)
            count++;
    }
    return count;
}

/* Waits for every worker. Returns how many failed. */
static int reap(const pid_t *pids, int n)
{
    int failed = 0;
    for (int i = 0; i < n; i++) {
        int status;
        pid_t got;
        do
            got = waitpid(pids[i], &status, 0);
        while (got < 0 && errno == EINTR);
        if (got < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            log_info("worker %d (pid %d) failed", i, (int)pids[i]);
            failed++;
        }
    }
    return failed;
}

/* One line of JSON: the totals, then every worker. */
static void print_results(const options_t *opt, const result_t *results, int n)
{
    unsigned long long units[2] = {0};
    double per_s[2] = {0};
    for (int i = 0; i < n; i++) {
        int io = strcmp(results[i].kind, "io") == 0;
        units[io] += results[i].units;
        if (results[i].seconds > 0)
            per_s[io] += (double)results[i].units / results[i].seconds;
    }
    printf(
        "{\"kind\":\"%s\",\"workers\":%d,\"seed\":%d,\"cpu_units\":%llu,\"cpu_units_per_s\":%.3f,"
        "\"io_units\":%llu,\"io_units_per_s\":%.3f,\"results\":[",
        opt->mixed ? "mixed" : "cpu", opt->workers, opt->seed, units[0], per_s[0], units[1],
        per_s[1]);
    for (int i = 0; i < n; i++)
        printf("%s{\"kind\":\"%s\",\"units\":%llu,\"seconds\":%.3f,\"checksum\":%llu}",
               i ? "," : "", results[i].kind, results[i].units, results[i].seconds,
               results[i].checksum);
    puts("]}");
}

static int run_parent(const options_t *opt)
{
    pid_t pids[MAX_WORKERS];
    result_t results[MAX_WORKERS];
    sigset_t unblocked;
    int fd = -1;
    int started = start_workers(opt, pids, &fd, &unblocked);
    if (started < opt->workers)
        stop = 1; /* too little load is worse than none: give up */
    int finished = started > 0 ? collect(fd, pids, started, results, &unblocked) : 0;
    int failed = reap(pids, started);
    if (fd >= 0)
        close(fd);
    if (failed > 0 || finished < opt->workers) {
        log_info("only %d of %d workers finished: no result", finished, opt->workers);
        return 1;
    }
    print_results(opt, results, finished);
    return fflush(stdout) == 0 ? 0 : 1;
}

/* ---- options ---- */

static void usage(FILE *out)
{
    fprintf(out, "usage: stressgen [--workers N] [--kind cpu|mixed] [--duration S] [--warmup S]\n"
                 "                 [--seed K] [--io-dir DIR]\n"
                 "  --workers   number of worker processes (2 per CPU)\n"
                 "  --kind      cpu: all compute; mixed: every second one does disk I/O (cpu)\n"
                 "  --duration  seconds to count work for; 0: until SIGTERM or Ctrl+C (60)\n"
                 "  --warmup    seconds of work before counting starts (0)\n"
                 "  --seed      the same seed gives the same work (1)\n"
                 "  --io-dir    where the workers put their files (" DEFAULT_IO_DIR ")\n"
                 "Prints one line of JSON: units of work, in total, per second and per worker.\n");
}

/* Returns the exit status, or -1 to go on. */
static int parse_options(int argc, char **argv, options_t *opt)
{
    static const struct option options[] = {{"workers", required_argument, NULL, 'n'},
                                            {"kind", required_argument, NULL, 'k'},
                                            {"duration", required_argument, NULL, 'd'},
                                            {"warmup", required_argument, NULL, 'u'},
                                            {"seed", required_argument, NULL, 's'},
                                            {"io-dir", required_argument, NULL, 'i'},
                                            {"worker", required_argument, NULL, 'W'},
                                            {"help", no_argument, NULL, 'h'},
                                            {NULL, 0, NULL, 0}};
    bool ok = true;
    int c;
    while (ok && (c = getopt_long(argc, argv, "", options, NULL)) != -1) {
        if (c == 'n')
            ok = parse_int(optarg, 1, MAX_WORKERS, &opt->workers);
        else if (c == 'k') {
            opt->mixed = strcmp(optarg, "mixed") == 0;
            ok = opt->mixed || strcmp(optarg, "cpu") == 0;
        } else if (c == 'd')
            ok = parse_int(optarg, 0, 86400, &opt->duration_s);
        else if (c == 'u')
            ok = parse_int(optarg, 0, 3600, &opt->warmup_s);
        else if (c == 's')
            ok = parse_int(optarg, 0, 1000000000, &opt->seed);
        else if (c == 'i')
            opt->io_dir = optarg;
        else if (c == 'W') { /* internal: set by exec_worker() */
            opt->worker = optarg;
            ok = strcmp(optarg, "cpu") == 0 || strcmp(optarg, "io") == 0;
        } else if (c == 'h') {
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
    options_t opt = {.duration_s = 60, .seed = 1, .io_dir = DEFAULT_IO_DIR};
    opt.workers = 2 * (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (opt.workers < 1 || opt.workers > MAX_WORKERS)
        opt.workers = MAX_WORKERS;
    int status = parse_options(argc, argv, &opt);
    if (status >= 0)
        return status;
    if (!catch_signals())
        return 1;
    if (opt.worker != NULL)
        return run_worker(&opt);
    stop_with_parent();
    return run_parent(&opt);
}
