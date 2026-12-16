/*
 * tests/test_ipc.c: the output of --dump. A process name may contain anything, and must neither
 * break the JSON (one object, one line) nor send control characters to the user's terminal.
 */
#include <stdlib.h>
#include <string.h>

#include "ipc.h"
#include "test.h"

static proc_sample_t hostile = {
    .pid = 42,
    .ppid = 7,
    .comm = "x\"\n\x1b[31m",
    .state = 'R',
    .num_threads = 3,
    .nice = -5,
    .policy = 3,
    .processor = 1,
    .cpu_ns = 1500000,
    .run_ns = 1250000,
    .wait_ns = 2000,
    .slices = 9,
    .vol_cs = 4,
    .nonvol_cs = 5,
};

typedef void writer_fn(FILE *, const snapshot_t *, const snapshot_t *, proctable_t *);

/* Runs one of the writers and returns its output; the caller frees it. */
static char *output_of(writer_fn *writer, const snapshot_t *before, const snapshot_t *snap,
                       proctable_t *table)
{
    char *text = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    CHECK(f != NULL);
    writer(f, before, snap, table);
    fclose(f);
    return text;
}

/* A table in which the process above is a spawner that wants 99% of a CPU. */
static proctable_t *table_with_state(void)
{
    bool is_new;
    proctable_t *table = proctable_new();
    proctable_begin(table);
    proc_state_t *st = proctable_see(table, 42, 0, &is_new);
    proctable_end(table);
    st->cls = HR_CLASS_INTERACTIVE;
    st->spawner = true;
    st->cpu_share = 0.451;
    st->run_share = 0.99;
    st->tau_burst_ms = 91.25;
    st->vol_ratio = 0.25;
    return table;
}

static void test_json(void)
{
    snapshot_t before = {.n_cpus = 2}, snap = before;
    before.cpus[0] = (cpu_ticks_t){10, 100};
    before.cpus[1] = (cpu_ticks_t){20, 200};
    snap.cpus[0] = (cpu_ticks_t){20, 140}; /* 10 of 40 ticks */
    snap.cpus[1] = (cpu_ticks_t){20, 200}; /* offline: its counters stand still */
    snap.t_wall = 12.5;
    snap.psi_cpu_avg10 = 1.25;
    snap.n_kthreads = 3;
    snap.procs = &hostile;
    snap.n_procs = 1;
    proctable_t *table = table_with_state();
    char *text = output_of(ipc_write_json, &before, &snap, table);
    CHECK(strcmp(text,
                 "{\"t\":12.500,\"kthreads\":3,\"psi_cpu_avg10\":1.25,"
                 "\"cpus\":[25.0,0.0],"
                 "\"procs\":[{\"pid\":42,\"ppid\":7,\"comm\":\"x\\\"\\u000a\\u001b[31m\","
                 "\"state\":\"R\",\"threads\":3,\"nice\":-5,\"policy\":\"BATCH\",\"cpu_last\":1,"
                 "\"cpu_ms\":1.500,\"run_ms\":1.250,\"wait_ms\":0.002,\"slices\":9,"
                 "\"vol_cs\":4,\"nonvol_cs\":5,\"cls\":\"BATCH\",\"fg\":false,\"spawner\":true,"
                 "\"denied\":false,\"cpu\":45.1,\"run\":99.0,\"tau_ms\":91.25,"
                 "\"vol_ratio\":0.25}]}\n") == 0);
    free(text);

    snap = (snapshot_t){.psi_cpu_avg10 = -1};
    text = output_of(ipc_write_json, &snap, &snap, table);
    CHECK(strstr(text, "\"psi_cpu_avg10\":null,\"cpus\":[],\"procs\":[]}\n") != NULL);
    free(text);
    proctable_free(table);
}

static void test_table(void)
{
    snapshot_t snap = {.n_cpus = 2, .psi_cpu_avg10 = -1, .procs = &hostile, .n_procs = 1};
    proctable_t *table = proctable_new(); /* empty: the process is not in it */
    char *text = output_of(ipc_write_table, &snap, &snap, table);
    CHECK(strstr(text, "UNKNOWN") != NULL);
    CHECK(strstr(text, "x\"??[31m") != NULL);
    CHECK(strchr(text, '\x1b') == NULL);
    int lines = 0;
    for (const char *c = text; *c; c++)
        lines += *c == '\n';
    CHECK(lines == 4); /* summary, heading, one process, legend */
    free(text);
    proctable_free(table);
}

int main(void)
{
    CHECK(strcmp(ipc_policy_name(0), "OTHER") == 0);
    CHECK(strcmp(ipc_policy_name(3), "BATCH") == 0);
    CHECK(strcmp(ipc_policy_name(7), "EXT") == 0);
    CHECK(strcmp(ipc_policy_name(-1), "?") == 0);
    CHECK(strcmp(ipc_policy_name(8), "?") == 0);
    test_json();
    test_table();
    return test_summary("test_ipc");
}
