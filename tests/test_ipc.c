/*
 * tests/test_ipc.c: the output of --dump, the lines for the GUI and its commands. A process name
 * may contain anything, and must neither break the JSON (one object, one line) nor send control
 * characters to the user's terminal. A GUI that hangs or crashes must not stop the daemon.
 */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "change.h"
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

/* ---- commands ---- */

static bool controls_are(controls_t *c, bool enabled, bool dry_run, int fg_pid, int period_ms)
{
    return atomic_load(&c->enabled) == enabled && atomic_load(&c->dry_run) == dry_run &&
           atomic_load(&c->fg_pid) == fg_pid && atomic_load(&c->period_ms) == period_ms;
}

static void test_commands(void)
{
    controls_t c = {.enabled = true, .period_ms = 200};
    CHECK(ipc_command("disable", &c) && controls_are(&c, false, false, 0, 200));
    CHECK(ipc_command("enable", &c) && controls_are(&c, true, false, 0, 200));
    CHECK(ipc_command("dryrun on", &c) && controls_are(&c, true, true, 0, 200));
    CHECK(ipc_command("dryrun off", &c) && controls_are(&c, true, false, 0, 200));
    CHECK(ipc_command("fg 4242", &c) && controls_are(&c, true, false, 4242, 200));
    CHECK(ipc_command("fg 0", &c) && controls_are(&c, true, false, 0, 200));
    CHECK(ipc_command("  period   500  ", &c) && controls_are(&c, true, false, 0, 500));
    CHECK(ipc_command("", &c) && ipc_command("  ", &c));
    fprintf(stderr, "(some errors follow: wrong commands)\n");
    static const char *const wrong[] = {"Enable",
                                        "enable now",
                                        "dryrun",
                                        "dryrun maybe",
                                        "fg",
                                        "fg -1",
                                        "fg 12x",
                                        "fg 99999999",
                                        "period 5",
                                        "period 0.5",
                                        "period 20000",
                                        "quit now",
                                        "enableeeeeeeeeeeeeeeeeeeeeeeee"};
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++)
        CHECK(ipc_command(wrong[i], &c) && controls_are(&c, true, false, 0, 500));
    CHECK(!ipc_command("quit", &c));
}

/* Lets the reader of commands loose on a text. Returns how much of it is left then. */
static size_t read_commands(const char *text, controls_t *c)
{
    int fd[2];
    char rest[4096];
    CHECK(pipe(fd) == 0 && write(fd[1], text, strlen(text)) == (ssize_t)strlen(text));
    close(fd[1]);
    ipc_read_commands(fd[0], c);
    ssize_t left = read(fd[0], rest, sizeof(rest));
    close(fd[0]);
    return left > 0 ? (size_t)left : 0;
}

static void test_reading_commands(void)
{
    char text[2048] = "";
    controls_t c = {.period_ms = 200};
    /* More than fits into the buffer of the reader, so some lines are cut in two. */
    for (int i = 0; i < 100; i++)
        snprintf(text + strlen(text), sizeof(text) - strlen(text), "fg %d\n%s", 1000 + i,
                 i == 98 ? "period 300\n" : "");
    strcat(text, "disable"); /* not a complete line */
    c.enabled = true;
    CHECK(read_commands(text, &c) == 0 && controls_are(&c, true, false, 1099, 300));

    memset(text, 'x', 700);
    strcpy(text + 700, "\nfg 7\n");
    CHECK(read_commands(text, &c) == 0 && controls_are(&c, true, false, 7, 300));

    read_commands("fg 8\nquit\nfg 9\n", &c);
    CHECK(atomic_load(&c.fg_pid) == 8);
}

/* ---- the lines for the GUI ---- */

static const status_t status = {.full_mode = true,
                                .enabled = true,
                                .fg_pid = 7,
                                .reserved_cpu = -1,
                                .overhead_pct = -1,
                                .dropped = 1,
                                .changes = 12};

/* Writes one line into a pipe and reads it back; the caller frees it. */
static char *line_of(stream_t *s, int from, const snapshot_t *snap, proctable_t *table)
{
    char *text = calloc(1, 8192);
    CHECK(stream_write(s, &status, snap, table) == 0);
    CHECK(read(from, text, 8191) > 0);
    return text;
}

static void test_lines(void)
{
    int fd[2];
    stream_t s;
    snapshot_t snap = {.n_cpus = 2, .period_ms = 200, .t_wall = 12.5, .psi_cpu_avg10 = 1.25};
    proctable_t *table = table_with_state();
    proc_state_t *st = proctable_find(table, 42);
    st->last = hostile;
    st->change = change_new(42, 0);
    st->change->now.nice = 10; /* it is being demoted */
    snap.procs = &hostile;
    snap.n_procs = 1;
    snap.cpus[0] = (cpu_ticks_t){10, 100};
    CHECK(pipe(fd) == 0);
    stream_open(&s, fd[1]);

    /* Once a second the load of the CPUs and all processes, also those that do nothing ... */
    char *text = line_of(&s, fd[0], &snap, table);
    CHECK(strcmp(text,
                 "{\"t\":12.500,\"mode\":\"full\",\"enabled\":true,\"dry_run\":false,"
                 "\"period_ms\":200,\"fg_pid\":7,\"reserved_cpu\":-1,\"dropped\":1,\"skipped\":0,"
                 "\"changes\":12,\"overhead_pct\":null,\"psi_cpu_avg10\":1.25,"
                 "\"cpus\":[0.0,0.0],\"full\":true,"
                 "\"procs\":[{\"pid\":42,\"comm\":\"x\\\"\\u000a\\u001b[31m\",\"cls\":\"BATCH\","
                 "\"fg\":false,\"spawner\":true,\"denied\":false,\"cpu\":45.1,\"run\":99.0,"
                 "\"tau_ms\":91.25,\"vol_ratio\":0.25,\"nice\":-5,\"policy\":\"BATCH\","
                 "\"cpu_last\":1,\"act\":\"demote\"}]}\n") == 0);
    free(text);
    snap.cpus[0] = (cpu_ticks_t){40, 200};
    text = line_of(&s, fd[0], &snap, table);
    CHECK(strstr(text, "\"cpus\":[30.0,0.0]") != NULL); /* since the line before */
    free(text);

    /* ... and in between only those with news: read in full, or another class. */
    snap.n_cpus = 0;
    text = line_of(&s, fd[0], &snap, table);
    CHECK(strstr(text, "\"full\":false,\"procs\":[]}\n") != NULL && strstr(text, "cpus") == NULL);
    free(text);
    st->changed = true;
    text = line_of(&s, fd[0], &snap, table);
    CHECK(strstr(text, "\"procs\":[{\"pid\":42") != NULL);
    free(text);

    change_free(st->change);
    proctable_free(table);
    stream_close(&s);
    close(fd[0]);
    close(fd[1]);
}

/* Nobody reads for a while. Lines are lost then, but no write may wait, and no line is torn. */
static void test_reader_that_hangs(void)
{
    enum { PROCS = 300 };
    static proc_sample_t procs[PROCS];
    int fd[2], lines = 0;
    stream_t s;
    snapshot_t snap = {.n_cpus = 1, .procs = procs, .n_procs = PROCS};
    proctable_t *table = proctable_new();
    proctable_begin(table);
    for (int i = 0; i < PROCS; i++) {
        bool is_new;
        procs[i].pid = i + 1;
        proctable_see(table, i + 1, 0, &is_new)->last = procs[i];
    }
    proctable_end(table);
    CHECK(pipe(fd) == 0);
    stream_open(&s, fd[1]);
    alarm(20); /* ends the test if a write waits */
    while (s.skipped < 3 && lines < 10000) {
        CHECK(stream_write(&s, &status, &snap, table) == 0);
        lines++;
    }
    CHECK(s.skipped == 3 && lines > 3);

    /* The reader is back: it gets all the other lines, and new ones find room again. */
    FILE *in = fdopen(fd[0], "r");
    char *text = NULL;
    size_t cap = 0;
    for (int i = 0; i < lines - 3; i++) {
        ssize_t n = getline(&text, &cap, in);
        CHECK(n > 10000 && strncmp(text, "{\"t\":", 5) == 0 && strcmp(text + n - 3, "]}\n") == 0);
    }
    CHECK(stream_write(&s, &status, &snap, table) == 0 && s.skipped == 3);
    CHECK(getline(&text, &cap, in) > 0 && strstr(text, "\"skipped\":3,") != NULL);
    alarm(0);

    fclose(in); /* and now it is gone */
    CHECK(stream_write(&s, &status, &snap, table) == EPIPE);
    free(text);
    stream_close(&s);
    close(fd[1]);
    proctable_free(table);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN); /* like the daemon */
    CHECK(strcmp(ipc_policy_name(0), "OTHER") == 0);
    CHECK(strcmp(ipc_policy_name(3), "BATCH") == 0);
    CHECK(strcmp(ipc_policy_name(7), "EXT") == 0);
    CHECK(strcmp(ipc_policy_name(-1), "?") == 0);
    CHECK(strcmp(ipc_policy_name(8), "?") == 0);
    test_json();
    test_table();
    test_commands();
    test_reading_commands();
    test_lines();
    test_reader_that_hangs();
    return test_summary("test_ipc");
}
