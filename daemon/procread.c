/* daemon/procread.c: see procread.h. It only reads: no function here changes a process. */
#include "procread.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "log.h"
#include "procparse.h"
#include "util.h"

#define KEEP_OPEN_AFTER 2    /* full readings in a row before the files of a process stay open */
#define MAX_OPEN_FILES 400   /* far below the usual limit of 1024 per process */
#define MAX_LOGGED_ERRORS 20 /* a broken /proc must not fill the disk with messages */

/* ---- errors ---- */

/* The text was not what the kernel writes: report that like a failed read. */
static bool bad_text(void)
{
    errno = EBADMSG;
    return false;
}

/* Processes exit all the time, also while we read them, so that is not worth a message. */
static void log_unless_gone(reader_t *r, pid_t pid)
{
    int err = errno;
    if (err == ENOENT || err == ESRCH || r->logged_errors >= MAX_LOGGED_ERRORS)
        return;
    log_error(err, pid, "cannot read process");
    if (++r->logged_errors == MAX_LOGGED_ERRORS)
        log_info("that was read error %d: further ones are not shown", MAX_LOGGED_ERRORS);
}

/* ---- files ---- */

bool procread_text(reader_t *r, int fd)
{
    /* One call gets it all: procfs produces the whole text at once if the buffer is big enough. */
    ssize_t n = pread(fd, r->buf, sizeof(r->buf) - 1, 0);
    r->buf[n > 0 ? n : 0] = '\0';
    return n >= 0;
}

static void close_file(reader_t *r, int *fd)
{
    if (*fd < 0)
        return;
    close(*fd); /* read-only, so there is nothing a failing close() could lose */
    *fd = -1;
    r->open_files--;
}

/*
 * Reads a file of one thread into r->buf. With keep, the file stays open in *fd, which saves
 * opening and closing it at the next reading.
 */
static bool read_thread_file(reader_t *r, pid_t pid, pid_t tid, const char *name, bool keep,
                             int *fd)
{
    char path[64];
    if (*fd >= 0) {
        if (procread_text(r, *fd))
            return true;
        close_file(r, fd); /* that process has exited, but the PID may have a new owner */
    }
    if (tid == pid) /* main thread: the files of the process are its files */
        snprintf(path, sizeof(path), "%d/%s", (int)pid, name);
    else
        snprintf(path, sizeof(path), "%d/task/%d/%s", (int)pid, (int)tid, name);
    *fd = openat(r->proc_fd, path, O_RDONLY | O_CLOEXEC);
    if (*fd < 0)
        return false;
    r->open_files++;
    bool ok = procread_text(r, *fd);
    int err = errno;
    if (!ok || !keep || r->open_files > r->max_open_files)
        close_file(r, fd);
    errno = err;
    return ok;
}

bool procread_stat(pid_t pid, proc_sample_t *out)
{
    char path[32], text[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[n > 0 ? n : 0] = '\0';
    return procparse_stat(text, out) == 0;
}

DIR *procread_list(reader_t *r, const char *path)
{
    int fd = openat(r->proc_fd, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = fd < 0 ? NULL : fdopendir(fd);
    if (dir == NULL) {
        log_unless_gone(r, 0);
        if (fd >= 0)
            close(fd);
    }
    return dir;
}

pid_t procread_next_id(reader_t *r, DIR *dir)
{
    for (;;) {
        errno = 0;
        const struct dirent *d = readdir(dir);
        if (d == NULL) {
            if (errno != 0)
                log_unless_gone(r, 0);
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

bool procread_init(reader_t *r, const char *root, cpu_time_fn cpu_time)
{
    struct rlimit limit;
    *r = (reader_t){.cpu_time = cpu_time ? cpu_time : real_cpu_time};
    r->max_open_files = MAX_OPEN_FILES;
    if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur / 2 < MAX_OPEN_FILES)
        r->max_open_files = (int)(limit.rlim_cur / 2);
    r->proc_fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return r->proc_fd >= 0;
}

void procread_done(reader_t *r)
{
    if (r->proc_fd >= 0)
        close(r->proc_fd);
    r->proc_fd = -1;
}

/* ---- threads (Ch4) ---- */

static void add_counts(counts_t *sum, const counts_t *c)
{
    sum->run_ns += c->run_ns;
    sum->wait_ns += c->wait_ns;
    sum->slices += c->slices;
    sum->vol_cs += c->vol_cs;
    sum->nonvol_cs += c->nonvol_cs;
}

/*
 * Brings the counters of one thread up to date. Returns false with errno set if the thread has
 * exited; t->c is then still its last reading.
 */
static bool read_thread(reader_t *r, proc_rec_t *p, pid_t pid, thread_rec_t *t, bool keep)
{
    counts_t c = {0};
    if (!read_thread_file(r, pid, t->tid, "schedstat", keep, &t->schedstat_fd))
        return false;
    if (procparse_schedstat(r->buf, &c.run_ns, &c.wait_ns, &c.slices) != 0)
        return bad_text();
    if (c.run_ns == t->c.run_ns && c.slices == t->c.slices) {
        /* It has not run since, so it cannot have been switched out either (Ch3). */
        c.vol_cs = t->c.vol_cs;
        c.nonvol_cs = t->c.nonvol_cs;
    } else {
        if (!read_thread_file(r, pid, t->tid, "status", keep, &t->status_fd))
            return false;
        if (procparse_switches(r->buf, &c.vol_cs, &c.nonvol_cs) != 0)
            return bad_text();
    }
    /* Counters never go down. If these did, the TID belongs to another thread now (one that calls
     * execve() takes over the TID of the main thread), and the old one has exited. */
    if (c.run_ns < t->c.run_ns)
        add_counts(&p->exited, &t->c);
    t->c = c;
    return true;
}

/* A thread has exited. What it did still counts, or the totals of its process would go down. */
static void retire_thread(reader_t *r, proc_rec_t *p, thread_rec_t *t)
{
    add_counts(&p->exited, &t->c);
    close_file(r, &t->schedstat_fd);
    close_file(r, &t->status_fd);
}

/* Reads the threads we know. Returns false if they are not (or no longer) all the threads. */
static bool read_known_threads(reader_t *r, proc_rec_t *p, pid_t pid, int num_threads, bool keep)
{
    if (p->n_threads == 0 || p->n_threads != (size_t)num_threads)
        return false;
    for (size_t i = 0; i < p->n_threads; i++)
        if (!read_thread(r, p, pid, &p->threads[i], keep))
            return false;
    return true;
}

/* Moves the record of a thread out of the old list, or starts a new one. */
static thread_rec_t take_thread(proc_rec_t *p, pid_t tid)
{
    for (size_t i = 0; i < p->n_threads; i++)
        if (p->threads[i].tid == tid) {
            thread_rec_t t = p->threads[i];
            p->threads[i].tid = 0;
            return t;
        }
    return (thread_rec_t){.tid = tid, .schedstat_fd = -1, .status_fd = -1};
}

/* Replaces the list of threads. Those that were not taken over into the new one have exited. */
static void set_threads(reader_t *r, proc_rec_t *p, thread_rec_t *list, size_t n)
{
    for (size_t i = 0; i < p->n_threads; i++)
        if (p->threads[i].tid != 0)
            retire_thread(r, p, &p->threads[i]);
    free(p->threads);
    p->threads = list;
    p->n_threads = n;
}

/* A process with one thread needs no listing: its TID is the PID. */
static bool read_only_thread(reader_t *r, proc_rec_t *p, pid_t pid, bool keep)
{
    thread_rec_t *t = malloc(sizeof(*t));
    if (t == NULL)
        return false;
    *t = take_thread(p, pid);
    bool ok = read_thread(r, p, pid, t, keep);
    if (!ok)
        log_unless_gone(r, pid);
    set_threads(r, p, t, 1);
    return ok;
}

/* Lists the threads of a process again and reads them all. Returns false if that fails. */
static bool list_threads(reader_t *r, proc_rec_t *p, pid_t pid, bool keep)
{
    char path[32];
    thread_rec_t *list = NULL;
    size_t n = 0, cap = 0;
    snprintf(path, sizeof(path), "%d/task", (int)pid);
    DIR *dir = procread_list(r, path);
    if (dir == NULL)
        return false;
    bool memory = true;
    for (pid_t tid = procread_next_id(r, dir); tid != 0; tid = procread_next_id(r, dir)) {
        thread_rec_t *v = grow(list, &cap, n + 1, sizeof(*v));
        memory = v != NULL;
        if (!memory)
            break;
        list = v;
        list[n] = take_thread(p, tid);
        if (read_thread(r, p, pid, &list[n], keep)) {
            n++;
        } else { /* it has exited after it was listed */
            log_unless_gone(r, tid);
            retire_thread(r, p, &list[n]);
        }
    }
    closedir(dir);
    set_threads(r, p, list, n);
    return memory && n > 0;
}

/* Brings the counters of all threads up to date. */
static bool read_threads(reader_t *r, proc_rec_t *p, pid_t pid, int num_threads, bool keep)
{
    if (read_known_threads(r, p, pid, num_threads, keep))
        return true;
    return num_threads > 1 ? list_threads(r, p, pid, keep) : read_only_thread(r, p, pid, keep);
}

/* ---- processes (Ch3) ---- */

static void sum_threads(const proc_rec_t *p, proc_sample_t *now)
{
    counts_t sum = p->exited;
    for (size_t i = 0; i < p->n_threads; i++)
        add_counts(&sum, &p->threads[i].c);
    now->run_ns = sum.run_ns;
    now->wait_ns = sum.wait_ns;
    now->slices = sum.slices;
    now->vol_cs = sum.vol_cs;
    now->nonvol_cs = sum.nonvol_cs;
}

/* The counters of a user process: its CPU-time clock and the sum over its threads. */
static bool read_counters(reader_t *r, proc_rec_t *p, pid_t pid, proc_sample_t *now, bool keep)
{
    now->t = now_s(CLOCK_MONOTONIC);
    if (r->cpu_time(pid, &p->clk, &now->cpu_ns) != 0)
        return false;
    /* If no thread has run since the last full reading, no counter can have changed. */
    bool ran = p->n_threads == 0 || now->cpu_ns != p->full_cpu_ns;
    if (ran && !read_threads(r, p, pid, now->num_threads, keep))
        return false;
    if (ran)
        p->quiet = 0;
    sum_threads(p, now);
    now->detailed = true;
    p->full_cpu_ns = now->cpu_ns;
    return true;
}

bool procread_full(reader_t *r, proc_rec_t *p, pid_t pid)
{
    proc_sample_t now = {0};
    bool keep = ++p->streak > KEEP_OPEN_AFTER;
    bool ok = read_thread_file(r, pid, pid, "stat", keep, &p->stat_fd) &&
              (procparse_stat(r->buf, &now) == 0 || bad_text());
    if (!ok) {
        log_unless_gone(r, pid);
        return false;
    }
    if (now.starttime != p->s.starttime) {
        /* First reading, or the PID has been recycled: (pid, starttime) identifies a process. */
        procread_forget(r, p);
        p->streak = 1;
        keep = false;
    }
    p->kthread = (now.flags & HR_PF_KTHREAD) != 0 || now.ppid == 2;
    if (!p->kthread && !read_counters(r, p, pid, &now, keep))
        return false;
    p->s = now;
    return true;
}

bool procread_used_cpu(reader_t *r, proc_rec_t *p, unsigned long long min_ns)
{
    unsigned long long cpu_ns;
    if (r->cpu_time(p->s.pid, &p->clk, &cpu_ns) != 0)
        return true;
    p->s.cpu_ns = cpu_ns;
    return cpu_ns - p->full_cpu_ns >= min_ns;
}

proc_rec_t procread_take(proc_rec_t *from)
{
    proc_rec_t p = *from;
    from->threads = NULL;
    from->n_threads = 0;
    from->stat_fd = -1;
    return p;
}

static void close_files(reader_t *r, proc_rec_t *p)
{
    close_file(r, &p->stat_fd);
    for (size_t i = 0; i < p->n_threads; i++) {
        close_file(r, &p->threads[i].schedstat_fd);
        close_file(r, &p->threads[i].status_fd);
    }
}

void procread_skip(reader_t *r, proc_rec_t *p)
{
    if (p->streak > KEEP_OPEN_AFTER)
        close_files(r, p);
    p->streak = 0;
    p->quiet++;
}

void procread_forget(reader_t *r, proc_rec_t *p)
{
    close_files(r, p);
    free(p->threads);
    *p = PROC_REC_EMPTY;
}
