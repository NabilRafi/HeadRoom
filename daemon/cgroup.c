/* daemon/cgroup.c: see cgroup.h. Everything here is done by reading and writing small files. */
#include "cgroup.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "log.h"
#include "util.h"

/* ---- files ---- */

/* The path of a file of a cgroup. Returns false if it does not fit. */
static bool path_of(char *path, size_t cap, const cgroup_t *g, const char *group, const char *file)
{
    int n = snprintf(path, cap, "%s%s%s%s", g->mount, group, file[0] != '\0' ? "/" : "", file);
    return n > 0 && (size_t)n < cap;
}

/* Writes a word into a file of a cgroup. Returns 0 or an errno value. */
static int write_word(const cgroup_t *g, const char *group, const char *file, const char *word)
{
    char path[4096 + 128];
    if (!path_of(path, sizeof(path), g, group, file))
        return ENAMETOOLONG;
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return errno;
    int err = write(fd, word, strlen(word)) < 0 ? errno : 0;
    close(fd);
    return err;
}

static int write_number(const cgroup_t *g, const char *group, const char *file, int number)
{
    char word[16];
    snprintf(word, sizeof(word), "%d", number);
    return write_word(g, group, file, word);
}

/* Does a file of the root cgroup list the CPU controller? The names are separated by spaces. */
static bool lists_cpu(const cgroup_t *g, const char *file)
{
    char path[128], text[512], *rest = text;
    if (!path_of(path, sizeof(path), g, "", file))
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : 0;
    if (fd >= 0)
        close(fd);
    text[n > 0 ? n : 0] = '\0';
    for (char *word; (word = strsep(&rest, " \n")) != NULL;)
        if (strcmp(word, "cpu") == 0)
            return true;
    return false;
}

/* ---- the group ---- */

bool cgroup_open(cgroup_t *g, const char *mount, const char *name, int weight)
{
    char path[128];
    *g = (cgroup_t){0};
    snprintf(g->mount, sizeof(g->mount), "%s", mount);
    snprintf(g->name, sizeof(g->name), "%s", name);
    if (!path_of(path, sizeof(path), g, g->name, ""))
        return false;
    if (!lists_cpu(g, "cgroup.controllers")) {
        log_info("no cgroup v2 with a CPU controller in %s", mount);
        return false;
    }
    int err = 0;
    if (!lists_cpu(g, "cgroup.subtree_control")) {
        err = write_word(g, "", "cgroup.subtree_control", "+cpu");
        g->enabled_cpu = err == 0;
    }
    if (err == 0 && mkdir(path, 0755) != 0 && errno != EEXIST)
        err = errno;
    if (err == 0)
        err = write_number(g, g->name, "cpu.weight", weight);
    if (err == 0)
        return true;
    log_error(err, 0, "cannot create the cgroup %s", path);
    cgroup_close(g);
    return false;
}

void cgroup_close(cgroup_t *g)
{
    char path[128];
    if (path_of(path, sizeof(path), g, g->name, "") && rmdir(path) != 0 && errno != ENOENT)
        log_error(errno, 0, "cannot remove the cgroup %s", path);
    int err = g->enabled_cpu ? write_word(g, "", "cgroup.subtree_control", "-cpu") : 0;
    if (err != 0)
        log_error(err, 0, "cannot switch the CPU controller off again");
    g->enabled_cpu = false;
}

char *cgroup_of(pid_t pid)
{
    char path[32], *line = NULL, *found = NULL;
    size_t cap = 0;
    snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)pid);
    FILE *f = fopen(path, "re");
    if (f == NULL)
        return NULL;
    while (found == NULL && getline(&line, &cap, f) > 0) {
        if (strncmp(line, "0::", 3) != 0) /* the line for cgroup v2 */
            continue;
        line[strcspn(line, "\n")] = '\0';
        found = strdup(line + 3);
    }
    free(line);
    fclose(f);
    return found;
}

char *cgroup_to_leave(pid_t pid)
{
    /* systemd keeps the login sessions and the apps of all users here. */
    static const char users[] = "/user.slice/";
    char *path = cgroup_of(pid);
    if (path == NULL || strncmp(path, users, strlen(users)) == 0)
        return path;
    if (strcmp(path, "/") == 0) {
        path[0] = '\0';
        return path;
    }
    free(path);
    return NULL;
}

bool cgroup_has(const cgroup_t *g, pid_t pid)
{
    char *path = cgroup_of(pid);
    bool here = path != NULL && strcmp(path, g->name) == 0;
    free(path);
    return here;
}

pid_t *cgroup_members(const cgroup_t *g, size_t *n)
{
    char path[128];
    pid_t *pids = NULL;
    size_t cap = 0;
    *n = 0;
    if (!path_of(path, sizeof(path), g, g->name, "cgroup.procs"))
        return NULL;
    FILE *f = fopen(path, "re");
    if (f == NULL)
        return NULL;
    for (int pid; fscanf(f, "%d", &pid) == 1;) {
        pid_t *bigger = grow(pids, &cap, *n + 1, sizeof(*pids));
        if (bigger == NULL)
            break;
        pids = bigger;
        pids[(*n)++] = pid;
    }
    fclose(f);
    return pids;
}

int cgroup_take(const cgroup_t *g, pid_t pid)
{
    return write_number(g, g->name, "cgroup.procs", pid);
}

int cgroup_give_back(const cgroup_t *g, pid_t pid, const char *to)
{
    int err = write_number(g, to, "cgroup.procs", pid);
    if (err == 0 || err == ESRCH || to[0] == '\0')
        return err;
    /* systemd removes the group of an app or a session with its last process, and a group that has
     * groups below it takes no processes (the rule "no internal processes" of cgroup v2). */
    log_info("pid %d goes to the root cgroup, because its own is not available any more: %s (%s)",
             (int)pid, to, strerror(err));
    return write_number(g, "", "cgroup.procs", pid);
}
