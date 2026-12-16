/*
 * daemon/main.c: headroomd entry point.
 *
 * So far only --dump works: one snapshot of all processes. The classifier arrives in Phase 3, the
 * policy engine in Phase 4, and the daemon itself (sampler, policy and IPC threads) in Phase 5.
 */
#include <errno.h>
#include <getopt.h>
#include <stdio.h>

#include "ipc.h"
#include "log.h"
#include "sampler.h"

#define HR_VERSION "0.1.0 (phase 1: sampler)"
#define DEFAULT_PERIOD_MS 200

static void usage(FILE *out)
{
    fprintf(out, "usage: headroomd --dump [--json]\n"
                 "  --dump     print one table of all processes and exit (no root needed)\n"
                 "  --json     with --dump: print one line of JSON instead\n"
                 "  --version  print the version\n"
                 "  --help     print this help\n"
                 "The daemon itself and the other options in docs/SPEC.md F5 are not there yet.\n");
}

/* Takes one snapshot and prints it. Returns the exit status. */
static int dump(bool json)
{
    int status = 1;
    snapshot_t snap = {0};
    sampler_t *sampler = sampler_new("/proc", DEFAULT_PERIOD_MS, NULL);
    if (sampler != NULL && sampler_sample(sampler, &snap) == 0) {
        if (json)
            ipc_write_json(stdout, &snap);
        else
            ipc_write_table(stdout, &snap);
        if (fflush(stdout) == 0 && !ferror(stdout))
            status = 0;
        else
            log_error(errno, 0, "cannot write to stdout");
    }
    snapshot_free(&snap);
    sampler_free(sampler);
    return status;
}

int main(int argc, char **argv)
{
    static const struct option options[] = {{"dump", no_argument, NULL, 'd'},
                                            {"json", no_argument, NULL, 'j'},
                                            {"version", no_argument, NULL, 'v'},
                                            {"help", no_argument, NULL, 'h'},
                                            {NULL, 0, NULL, 0}};
    bool want_dump = false, json = false;
    int opt;
    while ((opt = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (opt) {
        case 'd':
            want_dump = true;
            break;
        case 'j':
            json = true;
            break;
        case 'v':
            printf("headroomd %s\n", HR_VERSION);
            return 0;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }
    if (!want_dump || optind < argc) {
        usage(stderr);
        return 2;
    }
    return dump(json);
}
