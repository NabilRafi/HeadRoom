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

/* Runs one of the writers and returns its output; the caller frees it. */
static char *output_of(void (*writer)(FILE *, const snapshot_t *), const snapshot_t *snap)
{
    char *text = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&text, &size);
    CHECK(f != NULL);
    writer(f, snap);
    fclose(f);
    return text;
}

static void test_json(void)
{
    snapshot_t snap = {.t_wall = 12.5, .n_cpus = 2, .psi_cpu_avg10 = 1.25, .n_kthreads = 3};
    snap.cpus[0] = (cpu_ticks_t){10, 100};
    snap.cpus[1] = (cpu_ticks_t){20, 200};
    snap.procs = &hostile;
    snap.n_procs = 1;
    char *text = output_of(ipc_write_json, &snap);
    CHECK(strcmp(text,
                 "{\"t\":12.500,\"kthreads\":3,\"psi_cpu_avg10\":1.25,"
                 "\"cpu_ticks\":[{\"busy\":10,\"total\":100},{\"busy\":20,\"total\":200}],"
                 "\"procs\":[{\"pid\":42,\"ppid\":7,\"comm\":\"x\\\"\\u000a\\u001b[31m\","
                 "\"state\":\"R\",\"threads\":3,\"nice\":-5,\"policy\":\"BATCH\",\"cpu_last\":1,"
                 "\"cpu_ms\":1.500,\"run_ms\":1.250,\"wait_ms\":0.002,\"slices\":9,"
                 "\"vol_cs\":4,\"nonvol_cs\":5}]}\n") == 0);
    free(text);

    snap = (snapshot_t){.psi_cpu_avg10 = -1};
    text = output_of(ipc_write_json, &snap);
    CHECK(strstr(text, "\"psi_cpu_avg10\":null,\"cpu_ticks\":[],\"procs\":[]}\n") != NULL);
    free(text);
}

static void test_table(void)
{
    snapshot_t snap = {.n_cpus = 2, .psi_cpu_avg10 = -1, .procs = &hostile, .n_procs = 1};
    char *text = output_of(ipc_write_table, &snap);
    CHECK(strstr(text, "x\"??[31m") != NULL);
    CHECK(strchr(text, '\x1b') == NULL);
    int lines = 0;
    for (const char *c = text; *c; c++)
        lines += *c == '\n';
    CHECK(lines == 3); /* summary, heading, one process */
    free(text);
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
