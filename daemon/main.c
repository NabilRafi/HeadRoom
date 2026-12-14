/*
 * daemon/main.c: headroomd entry point.
 *
 * Phase 0 skeleton: only --help and --version work. The snapshot dump (--dump) arrives in
 * Phase 1, the classifier in Phase 3, the policy engine in Phase 4, and the sampler, policy and
 * IPC threads in Phase 5.
 */
#include <stdio.h>
#include <string.h>

#include "hr_sched_attr.h"
#include "hr_types.h"

#define HR_VERSION "0.0.1 (phase 0 skeleton)"

static void usage(FILE *out)
{
    fprintf(out, "usage: headroomd [--help] [--version]\n"
                 "(phase 0 skeleton: the options in docs/SPEC.md F5 are not implemented yet)\n");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("headroomd %s\n", HR_VERSION);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        usage(stdout);
        return 0;
    }
    usage(stderr);
    return 2;
}
