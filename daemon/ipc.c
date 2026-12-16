/* daemon/ipc.c: see ipc.h. */
#include "ipc.h"

#include "classifier.h"
#include "log.h"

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

/* What the classifier thinks of a process. cpu and run are in percent of one CPU. */
static void write_class(FILE *out, const proc_state_t *st)
{
    static const char *const yes_no[] = {"false", "true"};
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

void ipc_write_json(FILE *out, const snapshot_t *before, const snapshot_t *now, proctable_t *table)
{
    fprintf(out, "{\"t\":%.3f,\"kthreads\":%zu,\"psi_cpu_avg10\":", now->t_wall, now->n_kthreads);
    if (now->psi_cpu_avg10 >= 0)
        fprintf(out, "%.2f", now->psi_cpu_avg10);
    else
        fputs("null", out);
    fputs(",\"cpus\":[", out);
    for (int i = 0; i < now->n_cpus; i++)
        fprintf(out, "%s%.1f", i ? "," : "", load_pct(before, now, i));
    fputs("],\"procs\":[", out);
    for (size_t i = 0; i < now->n_procs; i++) {
        if (i > 0)
            fputc(',', out);
        write_process(out, &now->procs[i], state_of(table, now->procs[i].pid));
    }
    fputs("]}\n", out);
}
