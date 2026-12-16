/* daemon/ipc.c: see ipc.h. */
#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "classifier.h"
#include "config.h"
#include "log.h"
#include "policy.h"
#include "util.h"

#define PIPE_SIZE (1 << 20) /* the kernel allows this much without root */

/* ---- one snapshot (--dump) ---- */

const char *ipc_policy_name(int policy)
{
    /* Ch5: the scheduling classes of Linux, numbered as in the kernel's <linux/sched.h>. */
    static const char *const names[] = {"OTHER", "FIFO", "RR",       "BATCH",
                                        "ISO",   "IDLE", "DEADLINE", "EXT"};
    return policy >= 0 && policy < (int)(sizeof(names) / sizeof(names[0])) ? names[policy] : "?";
}

/* A process name for a terminal: control characters in it must not reach the user's screen. */
static const char *printable(char *dst, size_t cap, const char *name)
{
    size_t i = 0;
    for (; name[i] != '\0' && i < cap - 1; i++)
        dst[i] = name[i] >= ' ' && name[i] <= '~' ? name[i] : '?';
    dst[i] = '\0';
    return dst;
}

/* Load of one CPU between two snapshots, in percent. */
static double load_pct(const snapshot_t *before, const snapshot_t *now, int cpu)
{
    const cpu_ticks_t *a = &before->cpus[cpu], *b = &now->cpus[cpu];
    if (cpu >= before->n_cpus || b->total <= a->total || b->busy < a->busy)
        return 0;
    return 100.0 * (double)(b->busy - a->busy) / (double)(b->total - a->total);
}

static const proc_state_t *state_of(proctable_t *table, pid_t pid)
{
    static const proc_state_t unknown;
    const proc_state_t *st = proctable_find(table, pid);
    return st != NULL ? st : &unknown;
}

void ipc_write_table(FILE *out, const snapshot_t *before, const snapshot_t *now, proctable_t *table)
{
    char name[sizeof(now->procs->comm)];
    fprintf(out, "%zu processes (%zu kernel threads not shown), load of the CPUs", now->n_procs,
            now->n_kthreads);
    for (int i = 0; i < now->n_cpus; i++)
        fprintf(out, " %.0f%%", load_pct(before, now, i));
    if (now->psi_cpu_avg10 >= 0)
        fprintf(out, ", CPU pressure %.2f%% (some avg10)", now->psi_cpu_avg10);
    fprintf(out, "\n%7s %-15s S %3s %-8s %3s %4s %-11s %-3s %6s %6s %9s %12s\n", "PID", "COMM",
            "NI", "POLICY", "CPU", "THR", "CLASS", "", "CPU%", "WANT%", "BURST_MS", "RUN_MS");
    for (size_t i = 0; i < now->n_procs; i++) {
        const proc_sample_t *p = &now->procs[i];
        const proc_state_t *st = state_of(table, p->pid);
        fprintf(out, "%7d %-15s %c %3d %-8s %3d %4d %-11s %c%c%c %6.1f %6.1f %9.2f %12.1f\n",
                (int)p->pid, printable(name, sizeof(name), p->comm), p->state, p->nice,
                ipc_policy_name(p->policy), p->processor, p->num_threads,
                class_name(class_effective(st)), st->is_fg ? 'F' : ' ', st->spawner ? 'S' : ' ',
                st->denied ? 'P' : ' ', st->cpu_share * 100, st->run_share * 100, st->tau_burst_ms,
                (double)p->run_ns / 1e6);
    }
    fputs("CLASS: F = foreground app, S = spawner, P = protected (never changed)\n", out);
}

static const char *const yes_no[] = {"false", "true"};

/* What the classifier thinks of a process. cpu and run are in percent of one CPU. */
static void write_class(FILE *out, const proc_state_t *st)
{
    fprintf(out,
            "\"cls\":\"%s\",\"fg\":%s,\"spawner\":%s,\"denied\":%s,\"cpu\":%.1f,\"run\":%.1f,"
            "\"tau_ms\":%.2f,\"vol_ratio\":%.2f",
            class_name(class_effective(st)), yes_no[st->is_fg], yes_no[st->spawner],
            yes_no[st->denied], st->cpu_share * 100, st->run_share * 100, st->tau_burst_ms,
            st->vol_ratio);
}

static void write_process(FILE *out, const proc_sample_t *p, const proc_state_t *st)
{
    char name[sizeof(p->comm) * 6]; /* every character may become \u00XX */
    fprintf(out,
            "{\"pid\":%d,\"ppid\":%d,\"comm\":\"%s\",\"state\":\"%c\",\"threads\":%d,\"nice\":%d,"
            "\"policy\":\"%s\",\"cpu_last\":%d,\"cpu_ms\":%.3f,\"run_ms\":%.3f,\"wait_ms\":%.3f,"
            "\"slices\":%llu,\"vol_cs\":%llu,\"nonvol_cs\":%llu,",
            (int)p->pid, (int)p->ppid, log_json_escape(name, sizeof(name), p->comm), p->state,
            p->num_threads, p->nice, ipc_policy_name(p->policy), p->processor,
            (double)p->cpu_ns / 1e6, (double)p->run_ns / 1e6, (double)p->wait_ns / 1e6, p->slices,
            p->vol_cs, p->nonvol_cs);
    write_class(out, st);
    fputc('}', out);
}

/* A number that is not negative, or null if it is not known. */
static void write_known(FILE *out, const char *key, double value)
{
    if (value >= 0)
        fprintf(out, "\"%s\":%.2f,", key, value);
    else
        fprintf(out, "\"%s\":null,", key);
}

static void write_load(FILE *out, const snapshot_t *before, const snapshot_t *now)
{
    write_known(out, "psi_cpu_avg10", now->psi_cpu_avg10);
    fputs("\"cpus\":[", out);
    for (int i = 0; i < now->n_cpus; i++)
        fprintf(out, "%s%.1f", i ? "," : "", load_pct(before, now, i));
    fputs("],", out);
}

void ipc_write_json(FILE *out, const snapshot_t *before, const snapshot_t *now, proctable_t *table)
{
    fprintf(out, "{\"t\":%.3f,\"kthreads\":%zu,", now->t_wall, now->n_kthreads);
    write_load(out, before, now);
    fputs("\"procs\":[", out);
    for (size_t i = 0; i < now->n_procs; i++) {
        if (i > 0)
            fputc(',', out);
        write_process(out, &now->procs[i], state_of(table, now->procs[i].pid));
    }
    fputs("]}\n", out);
}

/* ---- commands ---- */

bool ipc_command(const char *line, controls_t *c)
{
    char word[16] = "", value[16] = "", extra;
    int number, n = sscanf(line, "%15s %15s %c", word, value, &extra);
    bool on = strcmp(value, "on") == 0, off = strcmp(value, "off") == 0;
    if (n <= 0)
        return true; /* an empty line */
    if (n == 1 && strcmp(word, "quit") == 0)
        return false;
    if (n == 1 && strcmp(word, "enable") == 0)
        atomic_store(&c->enabled, true);
    else if (n == 1 && strcmp(word, "disable") == 0)
        atomic_store(&c->enabled, false);
    else if (n == 2 && strcmp(word, "dryrun") == 0 && (on || off))
        atomic_store(&c->dry_run, on);
    else if (n == 2 && strcmp(word, "fg") == 0 && parse_int(value, 0, 1 << 22, &number))
        atomic_store(&c->fg_pid, number);
    else if (n == 2 && strcmp(word, "period") == 0 &&
             parse_int(value, MIN_PERIOD_MS, MAX_PERIOD_MS, &number))
        atomic_store(&c->period_ms, number);
    else
        log_error(EINVAL, 0, "not a command: %s", line);
    return true;
}

void ipc_read_commands(int fd, controls_t *c)
{
    char text[256];
    size_t n = 0; /* bytes of a line that is not complete yet */
    for (;;) {
        allow_cancel(true);
        ssize_t got = read(fd, text + n, sizeof(text) - 1 - n);
        allow_cancel(false);
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            log_error(errno, 0, "cannot read commands");
        if (got <= 0)
            return;
        n += (size_t)got;
        text[n] = '\0';
        char *line = text;
        for (char *end; (end = strchr(line, '\n')) != NULL; line = end + 1) {
            *end = '\0';
            if (!ipc_command(line, c))
                return;
        }
        n = strlen(line);
        if (n == sizeof(text) - 1) {
            log_error(EINVAL, 0, "this command is too long");
            n = 0;
        }
        memmove(text, line, n);
    }
}

/* ---- one line per sample ---- */

void stream_open(stream_t *s, int fd)
{
    struct stat info;
    *s = (stream_t){.fd = fd};
    if (fstat(fd, &info) != 0 || !S_ISFIFO(info.st_mode))
        return;
    (void)fcntl(fd, F_SETPIPE_SZ, PIPE_SIZE); /* if it is not allowed, the usual 64 KiB must do */
    int size = fcntl(fd, F_GETPIPE_SZ);
    s->pipe_size = size > 0 ? (size_t)size : 0;
}

void stream_close(stream_t *s)
{
    free(s->line);
    *s = (stream_t){.fd = -1};
}

static void write_status(FILE *out, const status_t *s, const snapshot_t *now, unsigned long skipped)
{
    fprintf(out,
            "{\"t\":%.3f,\"mode\":\"%s\",\"enabled\":%s,\"dry_run\":%s,\"period_ms\":%d,"
            "\"fg_pid\":%d,\"reserved_cpu\":%d,\"dropped\":%lu,\"skipped\":%lu,\"changes\":%lu,",
            now->t_wall, s->full_mode ? "full" : "user", yes_no[s->enabled], yes_no[s->dry_run],
            now->period_ms, s->fg_pid, s->reserved_cpu, s->dropped, skipped, s->changes);
    write_known(out, "overhead_pct", s->overhead_pct);
}

static void write_state(FILE *out, const proc_state_t *st)
{
    const proc_sample_t *p = &st->last;
    char name[sizeof(p->comm) * 6];
    fprintf(out, "{\"pid\":%d,\"comm\":\"%s\",", (int)p->pid,
            log_json_escape(name, sizeof(name), p->comm));
    write_class(out, st);
    fprintf(out, ",\"nice\":%d,\"policy\":\"%s\",\"cpu_last\":%d,\"act\":\"%s\"}", p->nice,
            ipc_policy_name(p->policy), p->processor, policy_act(st));
}

static void write_line(FILE *out, const stream_t *s, const status_t *status, const snapshot_t *now,
                       proctable_t *table)
{
    const bool full = now->n_cpus > 0;
    const char *comma = "";
    write_status(out, status, now, s->skipped);
    if (full)
        write_load(out, &s->load, now);
    fprintf(out, "\"full\":%s,\"procs\":[", yes_no[full]);
    for (size_t i = 0; i < now->n_procs; i++) {
        const proc_state_t *st = proctable_find(table, now->procs[i].pid);
        if (st == NULL || !(full || now->procs[i].detailed || st->changed))
            continue;
        fputs(comma, out);
        write_state(out, st);
        comma = ",";
    }
    fputs("]}\n", out);
}

/*
 * A write to a full pipe waits until somebody has read from it. So there has to be room before. A
 * pipe holds pages, and they are not always used to the end. But at least half of each is, so
 * whatever is not more than half the size of the pipe does fit.
 */
static bool has_room(const stream_t *s, size_t len)
{
    int unread;
    if (s->pipe_size == 0 || ioctl(s->fd, FIONREAD, &unread) != 0 || unread == 0)
        return true;
    return (size_t)unread + len <= s->pipe_size / 2;
}

static int write_all(int fd, const char *text, size_t len)
{
    while (len > 0) {
        allow_cancel(true);
        ssize_t n = write(fd, text, len);
        allow_cancel(false);
        if (n < 0 && errno != EINTR)
            return errno;
        if (n > 0) {
            text += n;
            len -= (size_t)n;
        }
    }
    return 0;
}

int stream_write(stream_t *s, const status_t *status, const snapshot_t *now, proctable_t *table)
{
    size_t len;
    int err = 0;
    FILE *out = open_memstream(&s->line, &len);
    if (out == NULL)
        return errno;
    write_line(out, s, status, now, table);
    if (fclose(out) != 0)
        err = errno;
    else if (has_room(s, len))
        err = write_all(s->fd, s->line, len);
    else
        s->skipped++;
    if (now->n_cpus > 0) {
        s->load = *now;
        s->load.procs = NULL; /* not ours */
    }
    free(s->line);
    s->line = NULL;
    return err;
}
