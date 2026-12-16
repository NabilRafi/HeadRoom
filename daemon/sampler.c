/*
 * daemon/sampler.c: see sampler.h.
 *
 * One tick walks /proc once. The sampler remembers every process from the tick before, so that it
 * can tell which ones ran; the remembered processes are kept sorted by PID and found by binary
 * search. Nothing here writes anywhere: sampling never changes a process.
 */
#include "sampler.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "procparse.h"

#define FULL_READ_EVERY_MS 5000 /* notices outside changes (renice) and recycled PIDs */
#define MAX_LOGGED_ERRORS 20    /* a broken /proc must not fill the disk with messages */

/* The counters of one thread, or the sum over several. */
typedef struct {
    unsigned long long run_ns, wait_ns, slices, vol_cs, nonvol_cs;
} counts_t;

typedef struct {
    pid_t tid;
    bool alive; /* found again by the reading in progress */
    counts_t c;
} thread_rec_t;

/* What the sampler remembers about one process. s comes first: lists are searched by s.pid. */
typedef struct {
    proc_sample_t s; /* last reading; s.pid = 0: never read */
    bool kthread;
    clockid_t clk;                  /* its CPU-time clock */
    unsigned long long full_cpu_ns; /* CPU time at the last full reading */
    thread_rec_t *threads;          /* its threads at the last full reading */
    size_t n_threads;
    counts_t exited; /* last known counters of threads that have exited */
} entry_t;

typedef struct {
    entry_t *v;
    size_t n, cap;
} entry_list_t;

struct sampler {
    char root[256];
    cpu_time_fn cpu_time;
    unsigned long long min_cpu_ns; /* CPU use since the last full reading that calls for another */
    unsigned long full_every;      /* ticks between full readings of a process that hardly runs */
    unsigned long tick;
    int proc_fd;            /* the open root directory, during a tick */
    entry_list_t prev, cur; /* processes of the last tick and of the tick in progress */
    thread_rec_t *scratch;  /* threads found by the reading in progress */
    size_t n_scratch, cap_scratch;
    int logged_errors;
    char buf[32768]; /* text of the file read last */
};

/* ---- small helpers ----------------------------------------------------------------------------
 */

static double now_s(clockid_t clk)
{
    struct timespec ts = {0};
    clock_gettime(clk, &ts); /* cannot fail for the fixed clocks used here */
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Grows an array to at least need items. Returns its new address, or NULL if there is no memory. */
static void *grow(void *v, size_t *cap, size_t need, size_t item_size)
{
    if (need <= *cap)
        return v;
    size_t n = *cap ? *cap : 64;
    while (n < need)
        n *= 2;
    void *bigger = realloc(v, n * item_size);
    if (bigger != NULL)
        *cap = n;
    return bigger;
}

/* Compares entry_t or proc_sample_t items, or a plain pid_t: the PID is the first member. */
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

/* ---- reading files ----------------------------------------------------------------------------
 */

/* Reads a file below dir_fd into s->buf. Returns false with errno set if that fails. */
static bool read_file(sampler_t *s, int dir_fd, const char *path)
{
    int fd = openat(dir_fd, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    /* One read() gets it all: procfs produces the whole text at once if the buffer is big enough.
     */
    ssize_t n = read(fd, s->buf, sizeof(s->buf) - 1);
    int err = errno;
    close(fd); /* read-only, so there is nothing a failing close() could lose */
    errno = err;
    if (n < 0)
        return false;
    s->buf[n] = '\0';
    return true;
}

static bool read_id_file(sampler_t *s, int dir_fd, pid_t id, const char *name)
{
    char path[32];
    snprintf(path, sizeof(path), "%d/%s", (int)id, name);
    return read_file(s, dir_fd, path);
}

/* The text was not what the kernel writes: report that like a failed read. */
static bool bad_text(void)
{
    errno = EBADMSG;
    return false;
}

/* Processes exit all the time, also while we read them, so that is not worth a message. */
static void log_unless_gone(sampler_t *s, pid_t pid)
{
    int err = errno;
    if (err == ENOENT || err == ESRCH || s->logged_errors >= MAX_LOGGED_ERRORS)
        return;
    log_error(err, pid, "cannot sample process");
    if (++s->logged_errors == MAX_LOGGED_ERRORS)
        log_info("that was sampling error %d: further ones are not shown", MAX_LOGGED_ERRORS);
}

/* The next PID in /proc, or TID in /proc/[pid]/task; 0 at the end. Other names are skipped. */
static pid_t next_id(sampler_t *s, DIR *dir)
{
    for (;;) {
        errno = 0;
        const struct dirent *d = readdir(dir);
        if (d == NULL) {
            if (errno != 0)
                log_unless_gone(s, 0);
            return 0;
        }
        char *end;
        long id = d->d_name[0] >= '1' && d->d_name[0] <= '9' ? strtol(d->d_name, &end, 10) : 0;
        if (id > 0 && id <= INT_MAX && *end == '\0')
            return (pid_t)id;
    }
}

/*
 * CPU time of a whole process, threads that have exited included, from its POSIX CPU-time clock
 * (clock_getcpuclockid(3)). Any user may read the clock of any process.
 */
static int real_cpu_time(pid_t pid, clockid_t *clk, unsigned long long *ns)
{
    struct timespec ts;
    if (*clk == 0) {
        clockid_t found;
        int err = clock_getcpuclockid(pid, &found);
        if (err != 0)
            return err;
        *clk = found;
    }
    if (clock_gettime(*clk, &ts) != 0)
        return errno;
    *ns = (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
    return 0;
}

/* ---- threads (Ch4) ----------------------------------------------------------------------------
 */

static void add_counts(counts_t *sum, const counts_t *c)
{
    sum->run_ns += c->run_ns;
    sum->wait_ns += c->wait_ns;
    sum->slices += c->slices;
    sum->vol_cs += c->vol_cs;
    sum->nonvol_cs += c->nonvol_cs;
}

/*
 * Finds a thread in the last full reading. Threads are listed in the same order every time, so the
 * search starts behind the previous hit (*hint) and normally succeeds at once.
 */
static thread_rec_t *find_thread(entry_t *e, pid_t tid, size_t *hint)
{
    for (size_t i = 0; i < e->n_threads; i++) {
        size_t k = (*hint + i) % e->n_threads;
        if (e->threads[k].tid == tid) {
            *hint = k + 1;
            return &e->threads[k];
        }
    }
    return NULL;
}

/* Reads the counters of one thread; dir_fd is /proc (for a main thread) or /proc/[pid]/task. */
static bool read_thread(sampler_t *s, int dir_fd, pid_t tid, const counts_t *before, counts_t *c)
{
    if (!read_id_file(s, dir_fd, tid, "schedstat"))
        return false;
    if (procparse_schedstat(s->buf, &c->run_ns, &c->wait_ns, &c->slices) != 0)
        return bad_text();
    if (before != NULL && before->run_ns == c->run_ns && before->slices == c->slices) {
        /* It has not run since, so it cannot have been switched out either (Ch3). */
        c->vol_cs = before->vol_cs;
        c->nonvol_cs = before->nonvol_cs;
        return true;
    }
    return read_id_file(s, dir_fd, tid, "status") &&
           (procparse_switches(s->buf, &c->vol_cs, &c->nonvol_cs) == 0 || bad_text());
}

/* Reads one thread of e into the scratch list. A thread that has just exited is left out. */
static void add_thread(sampler_t *s, entry_t *e, int dir_fd, pid_t tid, size_t *hint)
{
    thread_rec_t *before = find_thread(e, tid, hint);
    thread_rec_t now = {.tid = tid};
    if (!read_thread(s, dir_fd, tid, before ? &before->c : NULL, &now.c)) {
        log_unless_gone(s, tid);
        return;
    }
    thread_rec_t *v = grow(s->scratch, &s->cap_scratch, s->n_scratch + 1, sizeof(*v));
    if (v == NULL)
        return;
    s->scratch = v;
    s->scratch[s->n_scratch++] = now;
    /* Counters never go down. If these did, the TID belongs to another thread now (the thread that
     * calls execve() takes over the main thread's TID), and the old one has exited. */
    if (before != NULL && now.c.run_ns >= before->c.run_ns)
        before->alive = true;
}

/* Remembers the threads just read. Those that were not found again have exited: what they did
 * still counts, or the totals of the process would go down. */
static bool keep_threads(sampler_t *s, entry_t *e)
{
    if (s->n_scratch == 0)
        return false;
    for (size_t i = 0; i < e->n_threads; i++)
        if (!e->threads[i].alive)
            add_counts(&e->exited, &e->threads[i].c);
    thread_rec_t *v = realloc(e->threads, s->n_scratch * sizeof(*v));
    if (v == NULL)
        return false;
    memcpy(v, s->scratch, s->n_scratch * sizeof(*v));
    e->threads = v;
    e->n_threads = s->n_scratch;
    return true;
}

/*
 * Ch4: the kernel schedules threads, not processes, and /proc/[pid]/schedstat and status describe
 * only the main thread. A process whose main thread sleeps while four others compute would look
 * idle, so every thread in /proc/[pid]/task is read.
 */
static bool read_threads(sampler_t *s, entry_t *e, pid_t pid, int num_threads)
{
    size_t hint = 0;
    s->n_scratch = 0;
    if (num_threads <= 1) {
        add_thread(s, e, s->proc_fd, pid, &hint);
        return keep_threads(s, e);
    }
    char path[32];
    snprintf(path, sizeof(path), "%d/task", (int)pid);
    int fd = openat(s->proc_fd, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = fd < 0 ? NULL : fdopendir(fd);
    if (dir == NULL) {
        log_unless_gone(s, pid);
        if (fd >= 0)
            close(fd);
        return false;
    }
    for (pid_t tid = next_id(s, dir); tid != 0; tid = next_id(s, dir))
        add_thread(s, e, fd, tid, &hint);
    closedir(dir); /* closes fd too */
    return keep_threads(s, e);
}

/* ---- processes (Ch3) --------------------------------------------------------------------------
 */

static void sum_threads(const entry_t *e, proc_sample_t *now)
{
    counts_t sum = e->exited;
    for (size_t i = 0; i < e->n_threads; i++)
        add_counts(&sum, &e->threads[i].c);
    now->run_ns = sum.run_ns;
    now->wait_ns = sum.wait_ns;
    now->slices = sum.slices;
    now->vol_cs = sum.vol_cs;
    now->nonvol_cs = sum.nonvol_cs;
}

/* Reads one process in full. Returns false if it is gone. */
static bool read_process(sampler_t *s, entry_t *e, pid_t pid)
{
    proc_sample_t now = {0};
    bool ok = read_id_file(s, s->proc_fd, pid, "stat") &&
              (procparse_stat(s->buf, &now) == 0 || bad_text());
    if (!ok) {
        log_unless_gone(s, pid);
        return false;
    }
    if (now.starttime != e->s.starttime) {
        /* First reading, or the PID has been recycled: (pid, starttime) identifies a process. */
        free(e->threads);
        *e = (entry_t){0};
    }
    e->kthread = (now.flags & HR_PF_KTHREAD) != 0 || now.ppid == 2;
    if (!e->kthread) {
        now.t = now_s(CLOCK_MONOTONIC);
        if (s->cpu_time(pid, &e->clk, &now.cpu_ns) != 0)
            return false;
        /* If no thread has run since the last full reading, no counter can have changed. */
        bool ran = e->n_threads == 0 || now.cpu_ns != e->full_cpu_ns;
        if (ran && !read_threads(s, e, pid, now.num_threads))
            return false;
        sum_threads(e, &now);
        now.detailed = true;
        e->full_cpu_ns = now.cpu_ns;
    }
    e->s = now;
    return true;
}

/* Has the process used enough CPU since its last full reading to be worth another one? */
static bool used_cpu(sampler_t *s, entry_t *e)
{
    unsigned long long cpu_ns;
    if (s->cpu_time(e->s.pid, &e->clk, &cpu_ns) != 0)
        return true; /* gone, or the PID has a new owner: the stat file will tell */
    e->s.cpu_ns = cpu_ns;
    return cpu_ns - e->full_cpu_ns >= s->min_cpu_ns;
}

/* Takes a process out of the list of the last tick; all zero if it was not there. */
static entry_t take_entry(entry_list_t *list, pid_t pid)
{
    entry_t e = {0};
    entry_t *old = list->n ? bsearch(&pid, list->v, list->n, sizeof(*list->v), by_pid) : NULL;
    if (old != NULL) {
        e = *old;
        old->threads = NULL; /* now owned by the copy */
    }
    return e;
}

/* Remembers a process for the next tick and reports it, unless it is a kernel thread. */
static bool keep_entry(sampler_t *s, snapshot_t *snap, entry_t *e)
{
    entry_t *v = grow(s->cur.v, &s->cur.cap, s->cur.n + 1, sizeof(*v));
    if (v == NULL) {
        free(e->threads);
        return false;
    }
    s->cur.v = v;
    s->cur.v[s->cur.n++] = *e;
    if (e->kthread) {
        snap->n_kthreads++;
        return true;
    }
    proc_sample_t *p = grow(snap->procs, &snap->cap_procs, snap->n_procs + 1, sizeof(*p));
    if (p == NULL)
        return false;
    snap->procs = p;
    snap->procs[snap->n_procs++] = e->s;
    snap->n_detailed += e->s.detailed;
    return true;
}

/* Samples one PID. Returns false only if there is no memory left. */
static bool sample_pid(sampler_t *s, snapshot_t *snap, pid_t pid)
{
    entry_t e = take_entry(&s->prev, pid);
    /* Adding the PID spreads the regular full readings evenly over the ticks. */
    bool due = e.s.pid == 0 || (s->tick + (unsigned long)pid) % s->full_every == 0;
    e.s.detailed = false;
    if ((due || (!e.kthread && used_cpu(s, &e))) && !read_process(s, &e, pid)) {
        free(e.threads);
        return true;
    }
    return keep_entry(s, snap, &e);
}

/* ---- the tick ---------------------------------------------------------------------------------
 */

/* The time, the load of each CPU and the CPU pressure. A missing file costs only its numbers. */
static void read_system(sampler_t *s, snapshot_t *snap)
{
    snap->t_mono = now_s(CLOCK_MONOTONIC);
    snap->t_boot = now_s(CLOCK_BOOTTIME);
    snap->t_wall = now_s(CLOCK_REALTIME);
    if (!read_file(s, s->proc_fd, "stat") ||
        procparse_cpu_ticks(s->buf, &snap->cpu_all, snap->cpus, HR_MAX_CPUS, &snap->n_cpus) != 0)
        snap->n_cpus = 0;
    if (!read_file(s, s->proc_fd, "pressure/cpu") ||
        procparse_psi(s->buf, &snap->psi_cpu_avg10) != 0)
        snap->psi_cpu_avg10 = -1;
}

/* Forgets the processes that were not found again and makes this tick's list the last one. */
static void finish_tick(sampler_t *s, snapshot_t *snap)
{
    for (size_t i = 0; i < s->prev.n; i++)
        free(s->prev.v[i].threads);
    entry_list_t unused = s->prev;
    s->prev = s->cur;
    s->cur = unused;
    s->cur.n = 0;
    s->tick++;
    sort_by_pid(s->prev.v, s->prev.n, sizeof(*s->prev.v));
    sort_by_pid(snap->procs, snap->n_procs, sizeof(*snap->procs));
}

int sampler_sample(sampler_t *s, snapshot_t *snap)
{
    DIR *dir = opendir(s->root);
    if (dir == NULL) {
        log_error(errno, 0, "cannot open %s", s->root);
        return -1;
    }
    s->proc_fd = dirfd(dir);
    snap->n_procs = snap->n_kthreads = snap->n_detailed = 0;
    read_system(s, snap);

    bool ok = true;
    for (pid_t pid = next_id(s, dir); ok && pid != 0; pid = next_id(s, dir))
        ok = sample_pid(s, snap, pid);
    closedir(dir);
    finish_tick(s, snap);
    if (!ok)
        log_error(ENOMEM, 0, "snapshot dropped");
    return ok ? 0 : -1;
}

sampler_t *sampler_new(const char *root, int period_ms, cpu_time_fn cpu_time)
{
    sampler_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        log_error(errno, 0, "cannot create the sampler");
        return NULL;
    }
    snprintf(s->root, sizeof(s->root), "%s", root);
    s->cpu_time = cpu_time ? cpu_time : real_cpu_time;
    s->min_cpu_ns = (unsigned long long)period_ms * 1000000ULL / 100; /* 1% of one CPU */
    s->full_every = period_ms < FULL_READ_EVERY_MS ? FULL_READ_EVERY_MS / period_ms : 1;
    return s;
}

void sampler_free(sampler_t *s)
{
    if (s == NULL)
        return;
    for (size_t i = 0; i < s->prev.n; i++)
        free(s->prev.v[i].threads);
    free(s->prev.v);
    free(s->cur.v);
    free(s->scratch);
    free(s);
}

void snapshot_free(snapshot_t *snap)
{
    free(snap->procs);
    *snap = (snapshot_t){0};
}

static struct timespec add_ms(struct timespec t, int ms)
{
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_nsec -= 1000000000L;
        t.tv_sec++;
    }
    return t;
}

int sampler_wait(struct timespec *deadline, int period_ms)
{
    struct timespec now, next = add_ms(*deadline, period_ms);
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (next.tv_sec < now.tv_sec || (next.tv_sec == now.tv_sec && next.tv_nsec <= now.tv_nsec))
        next = add_ms(now, period_ms);
    *deadline = next;
    return clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
}
