/*
 * daemon/procparse.c: see procparse.h.
 *
 * Ch3 (processes): /proc/[pid]/stat is the kernel printing parts of the process's PCB (struct
 * task_struct) as one line of text. File formats: proc_pid_stat(5), proc_pid_status(5),
 * proc_stat(5) and the kernel's Documentation/scheduler/sched-stats.rst and
 * Documentation/accounting/psi.rst.
 */
#include "procparse.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Field numbers in /proc/[pid]/stat, as in proc_pid_stat(5). */
enum {
    F_STATE = 3,
    F_PPID = 4,
    F_FLAGS = 9,
    F_UTIME = 14,
    F_STIME = 15,
    F_NICE = 19,
    F_NUM_THREADS = 20,
    F_STARTTIME = 22,
    F_PROCESSOR = 39,
    F_POLICY = 41
};

/* Reads a decimal number at s that ends at a space, a newline or the end of the text. */
static int to_number(const char *s, long long *value)
{
    char *end;
    if (*s != '-' && (*s < '0' || *s > '9'))
        return -1;
    errno = 0;
    *value = strtoll(s, &end, 10);
    return errno == 0 && end != s && (*end == ' ' || *end == '\n' || *end == '\0') ? 0 : -1;
}

static int to_int(const char *s, int *value)
{
    long long v;
    if (to_number(s, &v) != 0 || v < INT_MIN || v > INT_MAX)
        return -1;
    *value = (int)v;
    return 0;
}

static int to_count(const char *s, unsigned long long *value)
{
    long long v;
    if (to_number(s, &v) != 0 || v < 0)
        return -1;
    *value = (unsigned long long)v;
    return 0;
}

/* Finds where fields 3 to F_POLICY start; s is the text after the ')' that ends field 2. */
static int split_fields(const char *s, const char *field[F_POLICY + 1])
{
    for (int i = F_STATE; i <= F_POLICY; i++) {
        s = strchr(s, ' ');
        if (s == NULL || s[1] == '\0' || s[1] == ' ' || s[1] == '\n')
            return -1;
        field[i] = ++s;
    }
    return 0;
}

int procparse_stat(const char *text, proc_sample_t *out)
{
    /*
     * Field 2 is the process name in parentheses, and a process can rename itself to anything, for
     * example "a) R 1 (b". Only numbers follow the name, so the last ')' is the real end of it.
     */
    const char *name = strchr(text, '(');
    const char *name_end = strrchr(text, ')');
    const char *field[F_POLICY + 1];
    unsigned long long flags;
    int pid, ppid;

    if (name == NULL || name_end == NULL || name_end < name || split_fields(name_end, field) != 0)
        return -1;
    if (to_int(text, &pid) != 0 || to_int(field[F_PPID], &ppid) != 0 ||
        to_count(field[F_FLAGS], &flags) != 0 || to_count(field[F_UTIME], &out->utime) != 0 ||
        to_count(field[F_STIME], &out->stime) != 0 || to_int(field[F_NICE], &out->nice) != 0 ||
        to_int(field[F_NUM_THREADS], &out->num_threads) != 0 ||
        to_count(field[F_STARTTIME], &out->starttime) != 0 ||
        to_int(field[F_PROCESSOR], &out->processor) != 0 ||
        to_int(field[F_POLICY], &out->policy) != 0)
        return -1;

    /* Names of kernel threads can be longer than 15 characters, so copy with a limit. */
    size_t len = (size_t)(name_end - name - 1);
    if (len > sizeof(out->comm) - 1)
        len = sizeof(out->comm) - 1;
    memcpy(out->comm, name + 1, len);
    out->comm[len] = '\0';

    out->pid = pid;
    out->ppid = ppid;
    out->state = *field[F_STATE];
    out->flags = (unsigned long)flags;
    return 0;
}

int procparse_schedstat(const char *text, unsigned long long *run_ns, unsigned long long *wait_ns,
                        unsigned long long *slices)
{
    const char *second = strchr(text, ' ');
    const char *third = second ? strchr(second + 1, ' ') : NULL;
    if (third == NULL)
        return -1;
    return to_count(text, run_ns) == 0 && to_count(second + 1, wait_ns) == 0 &&
                   to_count(third + 1, slices) == 0
               ? 0
               : -1;
}

/* Reads the number after a line that starts with key, e.g. "\nvoluntary_ctxt_switches:\t". */
static int line_count(const char *text, const char *key, unsigned long long *value)
{
    const char *line = strstr(text, key);
    return line ? to_count(line + strlen(key), value) : -1;
}

int procparse_switches(const char *text, unsigned long long *vol, unsigned long long *nonvol)
{
    /* The leading '\n' matters: "voluntary_..." is also the tail of "nonvoluntary_...". */
    return line_count(text, "\nvoluntary_ctxt_switches:\t", vol) == 0 &&
                   line_count(text, "\nnonvoluntary_ctxt_switches:\t", nonvol) == 0
               ? 0
               : -1;
}

/* Adds up " user nice system idle iowait irq softirq steal ..." (proc_stat(5)). */
static int sum_cpu_line(const char *s, cpu_ticks_t *out)
{
    enum { USER, NICE, SYSTEM, IDLE, IOWAIT, IRQ, SOFTIRQ, STEAL, N_TIMES };
    unsigned long long t[N_TIMES];
    for (int i = 0; i < N_TIMES; i++) {
        s += strspn(s, " ");
        if (to_count(s, &t[i]) != 0)
            return -1;
        s += strcspn(s, " \n");
    }
    /* Guest time (fields 9 and 10) is already part of user and nice, so it is not added again. */
    out->busy = t[USER] + t[NICE] + t[SYSTEM] + t[IRQ] + t[SOFTIRQ] + t[STEAL];
    out->total = out->busy + t[IDLE] + t[IOWAIT];
    return 0;
}

int procparse_cpu_ticks(const char *text, cpu_ticks_t *all, cpu_ticks_t *cpus, int max, int *n_cpus)
{
    if (strncmp(text, "cpu ", 4) != 0 || sum_cpu_line(text + 4, all) != 0)
        return -1;
    memset(cpus, 0, (size_t)max * sizeof(*cpus));
    *n_cpus = 0;
    for (const char *line = strchr(text, '\n'); line && strncmp(line, "\ncpu", 4) == 0;
         line = strchr(line + 1, '\n')) {
        char *end;
        long cpu = strtol(line + 4, &end, 10);
        if (end == line + 4 || cpu < 0)
            return -1;
        if (cpu >= max)
            continue;
        if (sum_cpu_line(end, &cpus[cpu]) != 0)
            return -1;
        if (cpu >= *n_cpus)
            *n_cpus = (int)cpu + 1;
    }
    return *n_cpus > 0 ? 0 : -1;
}

int procparse_psi(const char *text, double *some_avg10)
{
    static const char key[] = "some avg10=";
    char *end;
    if (strncmp(text, key, sizeof(key) - 1) != 0)
        return -1;
    *some_avg10 = strtod(text + sizeof(key) - 1, &end);
    return end != text + sizeof(key) - 1 && *end == ' ' ? 0 : -1;
}

int procparse_last_pid(const char *text, pid_t *last)
{
    /* "0.17 0.30 0.63 1/405 3365": the fifth field (proc_loadavg(5)) */
    for (int i = 0; i < 4; i++) {
        text = strchr(text, ' ');
        if (text == NULL)
            return -1;
        text++;
    }
    int pid;
    if (to_int(text, &pid) != 0 || pid <= 0)
        return -1;
    *last = pid;
    return 0;
}
