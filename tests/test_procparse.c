/*
 * tests/test_procparse.c: the /proc parsers against captured files (tests/fixtures/proc) and
 * against input made to confuse them. Run from the top of the repository, as `make test` does.
 */
#include <string.h>

#include "procparse.h"
#include "test.h"

/* Loads a fixture file into a static buffer; an empty string if it cannot be read. */
static const char *fixture(const char *name)
{
    static char buf[8192];
    char path[128];
    size_t n = 0;
    snprintf(path, sizeof(path), "tests/fixtures/proc/%s", name);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (f != NULL) {
        n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    }
    buf[n] = '\0';
    return buf;
}

static void test_stat_of_ordinary_process(void)
{
    proc_sample_t s = {0};
    CHECK(procparse_stat(fixture("1/stat"), &s) == 0);
    CHECK(s.pid == 1);
    CHECK(s.ppid == 0);
    CHECK(strcmp(s.comm, "systemd") == 0);
    CHECK(s.state == 'S');
    CHECK(s.flags == 4194560UL);
    CHECK(s.utime == 456);
    CHECK(s.stime == 559);
    CHECK(s.nice == 0);
    CHECK(s.num_threads == 1);
    CHECK(s.starttime == 26);
    CHECK(s.processor == 1);
    CHECK(s.policy == 0);
}

static void test_stat_of_multithreaded_process(void)
{
    proc_sample_t s = {0};
    CHECK(procparse_stat(fixture("2385/stat"), &s) == 0);
    CHECK(strcmp(s.comm, "spin4") == 0);
    CHECK(s.num_threads == 5);
    CHECK(s.utime == 203); /* all threads together, in 10 ms ticks */
    CHECK(s.starttime == 52068);
}

static void test_kernel_threads(void)
{
    proc_sample_t s = {0};
    CHECK(procparse_stat(fixture("2/stat"), &s) == 0);
    CHECK((s.flags & HR_PF_KTHREAD) != 0);

    /* "kworker/u16:0-events_power_efficient" is cut to 15 characters, not written past the end */
    CHECK(procparse_stat(fixture("12/stat"), &s) == 0);
    CHECK(strcmp(s.comm, "kworker/u16:0-e") == 0);
    CHECK((s.flags & HR_PF_KTHREAD) != 0);
    CHECK(s.ppid == 2);
    CHECK(s.state == 'I');

    CHECK(procparse_stat(fixture("1/stat"), &s) == 0);
    CHECK((s.flags & HR_PF_KTHREAD) == 0);
}

/* Parses a stat line for a process with this name, nice value and policy. */
static int parse_named(const char *name, int nice, int policy, proc_sample_t *s)
{
    char line[512];
    snprintf(line, sizeof(line),
             "4242 (%s) S 7 1 1 0 -1 4194304 0 0 0 0 11 22 0 0 20 %d 3 0 9999 0 0 "
             "18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 2 0 %d 0 0 0 0 0 0 0 0 0 0 0\n",
             name, nice, policy);
    return procparse_stat(line, s);
}

static void test_tricky_names(void)
{
    proc_sample_t s = {0};
    CHECK(procparse_stat(fixture("2384/stat"), &s) == 0);
    CHECK(s.pid == 2384);
    CHECK(strcmp(s.comm, "(my) proc") == 0);
    CHECK(s.state == 'S');
    CHECK(s.ppid == 2383);
    CHECK(s.processor == 3);

    /* A name that looks like the fields after it, with a line break inside */
    CHECK(parse_named("a) R 1 (b\n", 0, 0, &s) == 0);
    CHECK(strcmp(s.comm, "a) R 1 (b\n") == 0);
    CHECK(s.state == 'S');
    CHECK(s.ppid == 7);
    CHECK(s.num_threads == 3);

    CHECK(parse_named("", 0, 0, &s) == 0);
    CHECK(strcmp(s.comm, "") == 0);
    CHECK(parse_named(")", 0, 0, &s) == 0);
    CHECK(strcmp(s.comm, ")") == 0);
}

static void test_nice_and_policy(void)
{
    proc_sample_t s = {0};
    CHECK(parse_named("x", -20, 0, &s) == 0 && s.nice == -20 && s.policy == 0);
    CHECK(parse_named("x", 19, 3, &s) == 0 && s.nice == 19 && s.policy == 3);
    CHECK(s.utime == 11 && s.stime == 22 && s.starttime == 9999 && s.processor == 2);
}

static void test_broken_stat_is_rejected(void)
{
    proc_sample_t s = {0};
    CHECK(procparse_stat("", &s) == -1);
    CHECK(procparse_stat(")(", &s) == -1);
    CHECK(procparse_stat("x (y) S 1 2 3", &s) == -1);

    /* Cut a valid line everywhere before its last needed field (41): never accepted. */
    char line[1024], cut[1024];
    snprintf(line, sizeof(line), "%s", fixture("1/stat"));
    const char *end = strrchr(line, ')');
    for (int i = 3; i <= 41; i++)
        end = strchr(end, ' ') + 1;
    int accepted = 0;
    for (size_t n = 0; n < (size_t)(end - line); n++) {
        memcpy(cut, line, n);
        cut[n] = '\0';
        accepted += procparse_stat(cut, &s) == 0;
    }
    CHECK(accepted == 0);
}

static void test_schedstat(void)
{
    unsigned long long run, wait, slices;
    CHECK(procparse_schedstat(fixture("2385/schedstat"), &run, &wait, &slices) == 0);
    CHECK(run == 1235646 && wait == 4876871 && slices == 2);
    CHECK(procparse_schedstat("0 0 0\n", &run, &wait, &slices) == 0);
    CHECK(run == 0 && wait == 0 && slices == 0);
    CHECK(procparse_schedstat("", &run, &wait, &slices) == -1);
    CHECK(procparse_schedstat("1 2\n", &run, &wait, &slices) == -1);
    CHECK(procparse_schedstat("1 x 3\n", &run, &wait, &slices) == -1);
    CHECK(procparse_schedstat("-1 2 3\n", &run, &wait, &slices) == -1);
}

static void test_switches(void)
{
    unsigned long long vol, nonvol;
    CHECK(procparse_switches(fixture("2385/task/2387/status"), &vol, &nonvol) == 0);
    CHECK(vol == 1 && nonvol == 51);
    CHECK(procparse_switches(fixture("1/status"), &vol, &nonvol) == 0);
    CHECK(vol == 2275 && nonvol == 1055);
    /* the first key is the tail of the second one and must not match there */
    CHECK(procparse_switches("Name:\tx\nnonvoluntary_ctxt_switches:\t9\n", &vol, &nonvol) == -1);
    CHECK(procparse_switches("", &vol, &nonvol) == -1);
}

static void test_cpu_ticks(void)
{
    cpu_ticks_t all, cpus[8];
    int n;
    CHECK(procparse_cpu_ticks(fixture("stat"), &all, cpus, 8, &n) == 0);
    CHECK(n == 4);
    CHECK(all.busy == 7839 && all.total == 192194);
    CHECK(cpus[0].busy == 1992 && cpus[0].total == 48016);
    CHECK(cpus[3].busy == 2089 && cpus[3].total == 47815);

    /* CPU 1 offline, guest time not counted twice, and more CPUs than we have room for */
    const char *text =
        "cpu  9 0 0 0 0 0 0 0 5 0\ncpu0 1 0 0 9 0 0 0 0 1 0\ncpu2 2 0 0 8 0 0 0 0 0 0\n"
        "cpu9 3 0 0 7 0 0 0 0 0 0\nintr 1 2 3\n";
    CHECK(procparse_cpu_ticks(text, &all, cpus, 8, &n) == 0);
    CHECK(n == 3);
    CHECK(all.busy == 9);
    CHECK(cpus[0].busy == 1 && cpus[0].total == 10);
    CHECK(cpus[1].total == 0);
    CHECK(cpus[2].busy == 2);

    CHECK(procparse_cpu_ticks("", &all, cpus, 8, &n) == -1);
    CHECK(procparse_cpu_ticks("cpu  1 2 3\n", &all, cpus, 8, &n) == -1);
    CHECK(procparse_cpu_ticks("intr 1 2 3\n", &all, cpus, 8, &n) == -1);
}

static void test_psi(void)
{
    double avg10;
    CHECK(procparse_psi(fixture("pressure/cpu"), &avg10) == 0);
    CHECK(avg10 > 0.079 && avg10 < 0.081);
    CHECK(procparse_psi("", &avg10) == -1);
    CHECK(procparse_psi("some avg10=x avg60=0.00\n", &avg10) == -1);
}

static void test_last_pid(void)
{
    pid_t last = 0;
    CHECK(procparse_last_pid(fixture("loadavg"), &last) == 0);
    CHECK(last == 3365);
    CHECK(procparse_last_pid("", &last) == -1);
    CHECK(procparse_last_pid("0.17 0.30 0.63 1/405\n", &last) == -1);
    CHECK(procparse_last_pid("0.17 0.30 0.63 1/405 x\n", &last) == -1);
    CHECK(procparse_last_pid("0.17 0.30 0.63 1/405 0\n", &last) == -1);
}

int main(void)
{
    test_stat_of_ordinary_process();
    test_stat_of_multithreaded_process();
    test_kernel_threads();
    test_tricky_names();
    test_nice_and_policy();
    test_broken_stat_is_rejected();
    test_schedstat();
    test_switches();
    test_cpu_ticks();
    test_psi();
    test_last_pid();
    return test_summary("test_procparse");
}
