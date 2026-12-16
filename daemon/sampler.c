/*
 * daemon/sampler.c: see sampler.h.
 *
 * The sampler remembers every process from the tick before, sorted by PID. One tick:
 *   1. reads the load of the CPUs and the last PID that the kernel has handed out;
 *   2. asks the CPU-time clock of every process it knows whether the process ran, and reads the
 *      files of those that did;
 *   3. looks at the PIDs handed out since the last tick to find new processes. Listing all of /proc
 *      is the most expensive step of all, so that happens only every 10 s, or when there are too
 *      many new PIDs.
 * Nothing here writes anywhere: sampling never changes a process.
 */
#include "sampler.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include "log.h"
#include "procparse.h"
#include "util.h"

#define FULL_READ_EVERY_MS 10000 /* notices outside changes, such as renice */
#define MAX_PROBES 200           /* more new PIDs than this: listing /proc is cheaper */
#define STEADY_AFTER 10          /* ticks of the same behaviour; then every second one will do */

typedef struct {
    proc_rec_t *v;
    size_t n, cap;
} rec_list_t;

struct sampler {
    reader_t r;
    int stat_fd, pressure_fd, loadavg_fd; /* stay open: opening a file costs more than reading it */
    int period_ms;
    unsigned long long min_cpu_ns; /* CPU use that calls for another full reading */
    unsigned long full_every;      /* ticks between full readings if it hardly runs */
    unsigned long load_every;      /* ticks between readings of the load of the CPUs */
    unsigned long tick;
    pid_t last_pid[2];    /* last PID handed out, at the last tick and the one before */
    bool reread_all;      /* this tick: PIDs may have been recycled, trust nothing */
    rec_list_t prev, cur; /* processes of the last tick and of the tick in progress */
};

/* ---- lists sorted by PID ---- */

/* Compares proc_rec_t or proc_sample_t items, or a plain pid_t: the PID is the first member. */
static int by_pid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;
    return (x > y) - (x < y);
}

/* /proc lists PIDs in ascending order already; the directories used by the tests may not. */
static void sort_by_pid(void *v, size_t n, size_t item_size)
{
    const char *p = v;
    for (size_t i = 1; i < n; i++)
        if (by_pid(p + (i - 1) * item_size, p + i * item_size) > 0) {
            qsort(v, n, item_size, by_pid);
            return;
        }
}

static proc_rec_t *find_record(rec_list_t *list, pid_t pid)
{
    return list->n ? bsearch(&pid, list->v, list->n, sizeof(*list->v), by_pid) : NULL;
}

/* ---- one process ---- */

/* Remembers a process for the next tick and reports it, unless it is a kernel thread. */
static bool keep_record(sampler_t *s, snapshot_t *snap, proc_rec_t *p)
{
    proc_rec_t *v = grow(s->cur.v, &s->cur.cap, s->cur.n + 1, sizeof(*v));
    if (v == NULL) {
        procread_forget(&s->r, p);
        return false;
    }
    s->cur.v = v;
    s->cur.v[s->cur.n++] = *p;
    if (p->kthread) {
        snap->n_kthreads++;
        return true;
    }
    proc_sample_t *out = grow(snap->procs, &snap->cap_procs, snap->n_procs + 1, sizeof(*out));
    if (out == NULL)
        return false;
    snap->procs = out;
    snap->procs[snap->n_procs++] = p->s;
    snap->n_detailed += p->s.detailed;
    return true;
}

/* Adding the PID spreads the readings of all processes evenly over the ticks. */
static unsigned long own_tick(const sampler_t *s, const proc_rec_t *p)
{
    return s->tick + (unsigned long)p->s.pid;
}

/*
 * A process that has been busy or asleep for a while will mostly go on like that. From then on it
 * gets a rest on every second tick: a busy one is not read, a sleeping one is not even asked.
 */
static bool rests(const sampler_t *s, const proc_rec_t *p)
{
    return (p->streak > STEADY_AFTER || p->quiet > STEADY_AFTER) && own_tick(s, p) % 2 == 1;
}

/* Is a full reading of a process that we know due? Also true if it has exited. */
static bool is_due(sampler_t *s, proc_rec_t *p)
{
    if (s->reread_all)
        return true;
    if (p->kthread)
        return false;
    if (own_tick(s, p) % s->full_every == 0)
        return true;
    if (!rests(s, p))
        return procread_used_cpu(&s->r, p, s->min_cpu_ns);
    return p->quiet == 0 && procread_used_cpu(&s->r, p, ULLONG_MAX); /* true if it has exited */
}

/*
 * Samples one process; old is what the last tick knew about it, or NULL if it is new. Returns false
 * only if there is no memory left.
 */
static bool sample_process(sampler_t *s, snapshot_t *snap, proc_rec_t *old, pid_t pid)
{
    proc_rec_t p = old != NULL ? procread_take(old) : PROC_REC_EMPTY;
    p.s.detailed = false;
    if (old != NULL && !is_due(s, &p)) {
        if (!rests(s, &p))
            procread_skip(&s->r, &p);
    } else if (!procread_full(&s->r, &p, pid)) { /* it has exited */
        procread_forget(&s->r, &p);
        return true;
    }
    return keep_record(s, snap, &p);
}

/* ---- finding the processes ---- */

/* Samples every process listed in /proc. */
static bool sample_listed(sampler_t *s, snapshot_t *snap)
{
    bool ok = true;
    DIR *dir = procread_list(&s->r, ".");
    if (dir == NULL)
        return false;
    for (pid_t pid = procread_next_id(&s->r, dir); ok && pid != 0;
         pid = procread_next_id(&s->r, dir))
        ok = sample_process(s, snap, find_record(&s->prev, pid), pid);
    closedir(dir);
    return ok;
}

/* Samples every process of the last tick. */
static bool sample_known(sampler_t *s, snapshot_t *snap)
{
    bool ok = true;
    for (size_t i = 0; ok && i < s->prev.n; i++)
        ok = sample_process(s, snap, &s->prev.v[i], s->prev.v[i].s.pid);
    return ok;
}

/*
 * Ch3 (process creation): the kernel hands out PIDs in increasing order, so a process that is not
 * known yet has a PID between the last one seen and the last one now. Most of these PIDs belong to
 * threads or have exited already; only a process has a CPU-time clock. The PIDs of the last tick
 * are tried once more, because a fork() that was still in progress had its PID but no clock yet.
 */
static bool sample_new(sampler_t *s, snapshot_t *snap, pid_t last_pid)
{
    bool ok = true;
    for (pid_t pid = s->last_pid[1] + 1; ok && pid <= last_pid; pid++) {
        clockid_t clk = 0;
        unsigned long long ns;
        if (find_record(&s->prev, pid) == NULL && s->r.cpu_time(pid, &clk, &ns) == 0)
            ok = sample_process(s, snap, NULL, pid);
    }
    return ok;
}

/* ---- the tick ---- */

/* The load of each CPU and the CPU pressure. A missing file costs only its numbers. */
static void read_load(sampler_t *s, snapshot_t *snap)
{
    snap->n_cpus = 0;
    snap->psi_cpu_avg10 = -1;
    if (s->load_every == 0 || s->tick % s->load_every != 0)
        return;
    if (!procread_text(&s->r, s->stat_fd) ||
        procparse_cpu_ticks(s->r.buf, &snap->cpu_all, snap->cpus, HR_MAX_CPUS, &snap->n_cpus) != 0)
        snap->n_cpus = 0;
    if (!procread_text(&s->r, s->pressure_fd) || procparse_psi(s->r.buf, &snap->psi_cpu_avg10) != 0)
        snap->psi_cpu_avg10 = -1;
}

/* Forgets the processes that were not found again and makes this tick's list the last one. */
static void finish_tick(sampler_t *s, snapshot_t *snap)
{
    for (size_t i = 0; i < s->prev.n; i++)
        procread_forget(&s->r, &s->prev.v[i]);
    rec_list_t unused = s->prev;
    s->prev = s->cur;
    s->cur = unused;
    s->cur.n = 0;
    s->tick++;
    sort_by_pid(s->prev.v, s->prev.n, sizeof(*s->prev.v));
    sort_by_pid(snap->procs, snap->n_procs, sizeof(*snap->procs));
}

int sampler_sample(sampler_t *s, snapshot_t *snap)
{
    snap->n_procs = snap->n_kthreads = snap->n_detailed = 0;
    snap->period_ms = s->period_ms;
    snap->t_mono = now_s(CLOCK_MONOTONIC);
    snap->t_boot = now_s(CLOCK_BOOTTIME);
    snap->t_wall = now_s(CLOCK_REALTIME);
    read_load(s, snap);

    /* Read before any process is looked at: whatever is created from now on gets a later PID. */
    pid_t last_pid = 0;
    if (!procread_text(&s->r, s->loadavg_fd) || procparse_last_pid(s->r.buf, &last_pid) != 0)
        last_pid = 0;
    /* The number goes down when the kernel starts again from the bottom. Only then can a PID be in
     * use for the second time, so everything is read again. */
    s->reread_all = last_pid < s->last_pid[0];

    bool list =
        s->reread_all || s->tick % s->full_every == 0 || last_pid - s->last_pid[1] > MAX_PROBES;
    bool ok =
        list ? sample_listed(s, snap) : sample_known(s, snap) && sample_new(s, snap, last_pid);
    s->last_pid[1] = s->last_pid[0];
    s->last_pid[0] = last_pid;
    finish_tick(s, snap);
    if (!ok) {
        log_info("snapshot dropped: it is not complete");
        s->last_pid[0] = INT_MAX; /* makes the next tick read everything again */
    }
    return ok ? 0 : -1;
}

void sampler_set_period(sampler_t *s, int period_ms)
{
    s->period_ms = period_ms;
    s->min_cpu_ns = (unsigned long long)period_ms * 1000000ULL / 100; /* 1% of one CPU */
    s->full_every = period_ms < FULL_READ_EVERY_MS ? FULL_READ_EVERY_MS / period_ms : 1;
}

void sampler_load_every(sampler_t *s, unsigned long n)
{
    s->load_every = n;
}

sampler_t *sampler_new(const char *root, int period_ms, cpu_time_fn cpu_time)
{
    sampler_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        log_error(errno, 0, "cannot create the sampler");
        return NULL;
    }
    sampler_set_period(s, period_ms);
    sampler_load_every(s, 1);
    s->stat_fd = s->pressure_fd = s->loadavg_fd = -1;
    if (!procread_init(&s->r, root, cpu_time) ||
        (s->stat_fd = openat(s->r.proc_fd, "stat", O_RDONLY | O_CLOEXEC)) < 0 ||
        (s->loadavg_fd = openat(s->r.proc_fd, "loadavg", O_RDONLY | O_CLOEXEC)) < 0) {
        log_error(errno, 0, "cannot read %s", root);
        sampler_free(s);
        return NULL;
    }
    /* May fail: a kernel without pressure information only costs us that one number. */
    s->pressure_fd = openat(s->r.proc_fd, "pressure/cpu", O_RDONLY | O_CLOEXEC);
    return s;
}

static void close_if_open(int fd)
{
    if (fd >= 0)
        close(fd);
}

void sampler_free(sampler_t *s)
{
    if (s == NULL)
        return;
    for (size_t i = 0; i < s->prev.n; i++)
        procread_forget(&s->r, &s->prev.v[i]);
    free(s->prev.v);
    free(s->cur.v);
    close_if_open(s->loadavg_fd);
    close_if_open(s->pressure_fd);
    close_if_open(s->stat_fd);
    procread_done(&s->r);
    free(s);
}

void snapshot_free(snapshot_t *snap)
{
    free(snap->procs);
    *snap = (snapshot_t){0};
}

int sampler_wait(struct timespec *deadline, int period_ms)
{
    struct timespec now, next = time_add_ms(*deadline, period_ms);
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (next.tv_sec < now.tv_sec || (next.tv_sec == now.tv_sec && next.tv_nsec <= now.tv_nsec))
        next = time_add_ms(now, period_ms);
    *deadline = next;
    return clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
}
