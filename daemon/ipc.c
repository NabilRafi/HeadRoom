/* daemon/ipc.c: see ipc.h. */
#include "ipc.h"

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

void ipc_write_table(FILE *out, const snapshot_t *snap)
{
    char name[sizeof(snap->procs->comm)];
    fprintf(out, "%zu processes (%zu kernel threads not shown), %d CPUs", snap->n_procs,
            snap->n_kthreads, snap->n_cpus);
    if (snap->psi_cpu_avg10 >= 0)
        fprintf(out, ", CPU pressure %.2f%% (some avg10)", snap->psi_cpu_avg10);
    fprintf(out, "\n%7s %-15s S %3s %-8s %3s %4s %12s %12s %9s %9s %9s\n", "PID", "COMM", "NI",
            "POLICY", "CPU", "THR", "RUN_MS", "WAIT_MS", "SLICES", "VOL_CS", "NONVOL_CS");
    for (size_t i = 0; i < snap->n_procs; i++) {
        const proc_sample_t *p = &snap->procs[i];
        fprintf(out, "%7d %-15s %c %3d %-8s %3d %4d %12.1f %12.1f %9llu %9llu %9llu\n", (int)p->pid,
                printable(name, sizeof(name), p->comm), p->state, p->nice,
                ipc_policy_name(p->policy), p->processor, p->num_threads, (double)p->run_ns / 1e6,
                (double)p->wait_ns / 1e6, p->slices, p->vol_cs, p->nonvol_cs);
    }
}

static void write_process(FILE *out, const proc_sample_t *p)
{
    char name[sizeof(p->comm) * 6]; /* every character may become \u00XX */
    fprintf(out,
            "{\"pid\":%d,\"ppid\":%d,\"comm\":\"%s\",\"state\":\"%c\",\"threads\":%d,\"nice\":%d,"
            "\"policy\":\"%s\",\"cpu_last\":%d,\"cpu_ms\":%.3f,\"run_ms\":%.3f,\"wait_ms\":%.3f,"
            "\"slices\":%llu,\"vol_cs\":%llu,\"nonvol_cs\":%llu}",
            (int)p->pid, (int)p->ppid, log_json_escape(name, sizeof(name), p->comm), p->state,
            p->num_threads, p->nice, ipc_policy_name(p->policy), p->processor,
            (double)p->cpu_ns / 1e6, (double)p->run_ns / 1e6, (double)p->wait_ns / 1e6, p->slices,
            p->vol_cs, p->nonvol_cs);
}

void ipc_write_json(FILE *out, const snapshot_t *snap)
{
    fprintf(out, "{\"t\":%.3f,\"kthreads\":%zu,\"psi_cpu_avg10\":", snap->t_wall, snap->n_kthreads);
    if (snap->psi_cpu_avg10 >= 0)
        fprintf(out, "%.2f", snap->psi_cpu_avg10);
    else
        fputs("null", out);
    fputs(",\"cpu_ticks\":[", out);
    for (int i = 0; i < snap->n_cpus; i++)
        fprintf(out, "%s{\"busy\":%llu,\"total\":%llu}", i ? "," : "", snap->cpus[i].busy,
                snap->cpus[i].total);
    fputs("],\"procs\":[", out);
    for (size_t i = 0; i < snap->n_procs; i++) {
        if (i > 0)
            fputc(',', out);
        write_process(out, &snap->procs[i]);
    }
    fputs("]}\n", out);
}
