/*
 * daemon/statefile.c: see statefile.h. The file looks like this:
 *
 *     headroom-state 1
 *     process 4242 1234567 /user.slice/user-1000.slice/session-2.scope
 *     thread 4242 0 0 0 f
 *     thread 4250 5 0 0 3
 *     end
 *
 * process: PID, start time, cgroup ("-": not moved). thread: TID, nice, policy, time slice (0: the
 * default), CPUs as a hexadecimal mask. The first thread is the main one; another one is only
 * listed if its settings differ.
 */
#include "statefile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "log.h"
#include "util.h"

#define FIRST_LINE "headroom-state 1\n"
#define MASK_DIGITS (CPU_SETSIZE / 4) /* 4 CPUs per hexadecimal digit */

static const char *path_of(char *path, size_t cap, const char *dir, const char *file)
{
    snprintf(path, cap, "%s/%s", dir, file);
    return path;
}

const char *statefile_dir(void)
{
    static char path[256];
    if (geteuid() == 0)
        return "/run/headroom";
    const char *run = getenv("XDG_RUNTIME_DIR");
    if (run != NULL && run[0] == '/' && strlen(run) < 200)
        return path_of(path, sizeof(path), run, "headroom");
    log_info("XDG_RUNTIME_DIR is not set, so there is no place for the state file");
    return NULL;
}

int statefile_lock(const char *dir)
{
    char path[320];
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
        log_error(errno, 0, "cannot create %s", dir);
        return -1;
    }
    int fd = open(path_of(path, sizeof(path), dir, "lock"),
                  O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        log_error(errno, 0, "cannot open %s", path);
    } else if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK)
            log_info("another headroomd is already running");
        else
            log_error(errno, 0, "cannot lock %s", path);
        close(fd);
        fd = -1;
    }
    return fd;
}

/* ---- writing ---- */

static void write_mask(FILE *f, const cpu_set_t *cpus)
{
    bool started = false;
    for (int digit = MASK_DIGITS - 1; digit >= 0; digit--) {
        unsigned value = 0;
        for (int bit = 0; bit < 4; bit++)
            value |= CPU_ISSET(digit * 4 + bit, cpus) ? 1U << bit : 0;
        started = started || value != 0;
        if (started)
            fprintf(f, "%x", value);
    }
}

static void write_record(FILE *f, const change_t *c)
{
    fprintf(f, "process %d %llu %s\n", (int)c->pid, c->starttime,
            c->cgroup != NULL ? c->cgroup[0] != '\0' ? c->cgroup : "/" : "-");
    for (size_t i = 0; i < c->n_orig; i++) {
        const sched_settings_t *s = &c->orig[i].s;
        fprintf(f, "thread %d %d %d %llu ", (int)c->orig[i].tid, s->nice, s->policy, s->slice);
        write_mask(f, &s->cpus);
        fputc('\n', f);
    }
}

/* Only its owner may write into the file: the next daemon, perhaps as root, does what it says. */
static FILE *create(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (f == NULL && fd >= 0)
        close(fd);
    return f;
}

bool statefile_write(const char *dir, change_t *const *list, size_t n)
{
    char temporary[320], path[320];
    FILE *f = create(path_of(temporary, sizeof(temporary), dir, "state.new"));
    bool ok = f != NULL;
    if (ok) {
        fputs(FIRST_LINE, f);
        for (size_t i = 0; i < n; i++)
            if (list[i]->n_orig > 0)
                write_record(f, list[i]);
        fputs("end\n", f);
        ok = ferror(f) == 0;
        ok =
            fclose(f) == 0 && ok; /* the kernel has all of it now, so it survives a crash of ours */
    }
    ok = ok && rename(temporary, path_of(path, sizeof(path), dir, "state")) == 0;
    if (!ok)
        log_error(errno, 0, "cannot write the state file in %s", dir);
    return ok;
}

void statefile_remove(const char *dir)
{
    char path[320];
    if (unlink(path_of(path, sizeof(path), dir, "state")) != 0 && errno != ENOENT)
        log_error(errno, 0, "cannot remove %s", path);
}

/* ---- reading ---- */

static bool read_mask(const char *text, cpu_set_t *cpus)
{
    size_t n = strspn(text, "0123456789abcdef");
    CPU_ZERO(cpus);
    if (n == 0 || n > MASK_DIGITS || text[n] != '\0')
        return false;
    for (size_t i = 0; i < n; i++) {
        char digit = text[n - 1 - i];
        unsigned value = (unsigned)(digit <= '9' ? digit - '0' : digit - 'a' + 10);
        for (size_t bit = 0; bit < 4; bit++)
            if (value >> bit & 1)
                CPU_SET(i * 4 + bit, cpus);
    }
    return CPU_COUNT(cpus) > 0;
}

/* "process 4242 1234567 /user.slice/..." */
static change_t *read_process(const char *line)
{
    int pid, at = 0;
    unsigned long long starttime;
    if (sscanf(line, "process %d %llu %n", &pid, &starttime, &at) != 2 || at == 0 || pid <= 1)
        return NULL;
    const char *group = line + at;
    change_t *c = change_new(pid, starttime);
    if (c == NULL || strcmp(group, "-") == 0)
        return c;
    c->cgroup = group[0] == '/' ? strdup(strcmp(group, "/") == 0 ? "" : group) : NULL;
    c->now.group = true;
    if (c->cgroup != NULL)
        return c;
    change_free(c);
    return NULL;
}

/* "thread 4242 0 0 0 f" */
static bool read_thread(const char *line, change_t *c)
{
    int tid, nice, policy;
    unsigned long long slice;
    char mask[MASK_DIGITS + 2]; /* one digit too many is noticed */
    sched_settings_t s;
    if (sscanf(line, "thread %d %d %d %llu %257s", &tid, &nice, &policy, &slice, mask) != 5 ||
        tid <= 1 || nice < -20 || nice > 19 || policy < 0 || !read_mask(mask, &s.cpus))
        return false;
    s.nice = nice;
    s.policy = policy;
    s.slice = slice;
    s.flags = 0;
    return change_add_thread(c, tid, &s);
}

typedef struct {
    change_t **list;
    size_t n, cap;
} records_t;

/* Handles one line. Returns false if it makes no sense. */
static bool read_line(records_t *r, const char *line)
{
    if (strncmp(line, "thread ", 7) == 0)
        return r->n > 0 && read_thread(line, r->list[r->n - 1]);
    change_t **list = grow(r->list, &r->cap, r->n + 1, sizeof(*list));
    if (list == NULL)
        return false;
    r->list = list;
    change_t *c = read_process(line);
    if (c == NULL)
        return false;
    c->from_file = true;
    r->list[r->n++] = c;
    return true;
}

static bool read_records(FILE *f, records_t *r)
{
    char *line = NULL;
    size_t cap = 0;
    bool ok = getline(&line, &cap, f) > 0 && strcmp(line, FIRST_LINE) == 0, end = false;
    while (ok && !end && getline(&line, &cap, f) > 0) {
        line[strcspn(line, "\n")] = '\0';
        end = strcmp(line, "end") == 0;
        ok = end || read_line(r, line);
    }
    for (size_t i = 0; ok && i < r->n; i++)
        ok = r->list[i]->n_orig > 0 && r->list[i]->orig[0].tid == r->list[i]->pid;
    free(line);
    return ok && end;
}

bool statefile_read(const char *dir, change_t ***list, size_t *n)
{
    char path[320];
    records_t r = {0};
    *list = NULL;
    *n = 0;
    FILE *f = fopen(path_of(path, sizeof(path), dir, "state"), "re");
    if (f == NULL) {
        if (errno != ENOENT)
            log_error(errno, 0, "cannot read %s", path);
        return errno == ENOENT;
    }
    bool ok = read_records(f, &r);
    fclose(f);
    if (!ok) {
        log_info("%s is damaged, so it is of no use", path);
        for (size_t i = 0; i < r.n; i++)
            change_free(r.list[i]);
        free(r.list);
        return false;
    }
    *list = r.list;
    *n = r.n;
    return true;
}
