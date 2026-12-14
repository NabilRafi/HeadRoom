/*
 * daemon/main.c: schedpilotd entry point.
 *
 * Phase 0 skeleton: only --help and --version work. The snapshot dump (--dump) arrives in
 * Phase 1, the classifier in Phase 3, the policy engine in Phase 4, and the sampler, policy and
 * IPC threads in Phase 5.
 */
#include <stdio.h>
#include <string.h>

#include "sp_sched_attr.h"
#include "sp_types.h"

#define SP_VERSION "0.0.1 (phase 0 skeleton)"

static void usage(FILE *out)
{
    fprintf(out, "usage: schedpilotd [--help] [--version]\n"
                 "(phase 0 skeleton: the options in docs/SPEC.md F5 are not implemented yet)\n");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("schedpilotd %s\n", SP_VERSION);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        usage(stdout);
        return 0;
    }
    usage(stderr);
    return 2;
}
