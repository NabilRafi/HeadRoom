/*
 * daemon/proctable.c: see proctable.h.
 *
 * The states are allocated one by one, so that their addresses never change, and are found through
 * a hash table with linked lists. An array of pointers to all of them makes walking over them easy.
 */
#include "proctable.h"

#include <errno.h>
#include <stdlib.h>

#include "log.h"
#include "util.h"

#define BUCKETS 1024 /* a power of two; a desktop has 100 to 400 processes */

typedef struct node {
    proc_state_t s; /* comes first: a pointer to it is a pointer to the node */
    unsigned long seen;
    struct node *next;
} node_t;

struct proctable {
    node_t *bucket[BUCKETS];
    node_t **all;
    size_t n, cap;
    unsigned long tick;
    proc_forget_fn on_forget;
    void *context; /* for on_forget */
};

/* PIDs are handed out one after the other, so their low bits spread them evenly. */
static node_t **bucket_of(proctable_t *t, pid_t pid)
{
    return &t->bucket[(unsigned)pid % BUCKETS];
}

proctable_t *proctable_new(void)
{
    proctable_t *t = calloc(1, sizeof(*t));
    if (t == NULL)
        log_error(errno, 0, "no memory for the process table");
    return t;
}

static void free_node(const proctable_t *t, node_t *node)
{
    if (t->on_forget != NULL)
        t->on_forget(&node->s, t->context);
    free(node);
}

void proctable_free(proctable_t *t)
{
    if (t == NULL)
        return;
    for (size_t i = 0; i < t->n; i++)
        free_node(t, t->all[i]);
    free(t->all);
    free(t);
}

void proctable_on_forget(proctable_t *t, proc_forget_fn fn, void *context)
{
    t->on_forget = fn;
    t->context = context;
}

static node_t *add_node(proctable_t *t, pid_t pid, unsigned long long starttime)
{
    node_t **all = grow(t->all, &t->cap, t->n + 1, sizeof(*all));
    if (all != NULL)
        t->all = all;
    node_t *node = all != NULL ? calloc(1, sizeof(*node)) : NULL;
    if (node == NULL) {
        log_error(errno, pid, "no memory for a process");
        return NULL;
    }
    node->s.last.pid = pid;
    node->s.last.starttime = starttime;
    node_t **head = bucket_of(t, pid);
    node->next = *head;
    *head = node;
    t->all[t->n++] = node;
    return node;
}

proc_state_t *proctable_see(proctable_t *t, pid_t pid, unsigned long long starttime, bool *is_new)
{
    node_t *node = *bucket_of(t, pid);
    while (node != NULL && (node->s.last.pid != pid || node->s.last.starttime != starttime))
        node = node->next;
    *is_new = node == NULL;
    if (node == NULL)
        node = add_node(t, pid, starttime);
    if (node == NULL)
        return NULL;
    node->seen = t->tick;
    return &node->s;
}

proc_state_t *proctable_find(proctable_t *t, pid_t pid)
{
    for (node_t *node = *bucket_of(t, pid); node != NULL; node = node->next)
        if (node->s.last.pid == pid && node->seen == t->tick)
            return &node->s;
    return NULL;
}

static void remove_node(proctable_t *t, node_t *node)
{
    node_t **link = bucket_of(t, node->s.last.pid);
    while (*link != node)
        link = &(*link)->next;
    *link = node->next;
    free_node(t, node);
}

void proctable_begin(proctable_t *t)
{
    t->tick++;
}

void proctable_end(proctable_t *t)
{
    size_t kept = 0;
    for (size_t i = 0; i < t->n; i++) {
        if (t->all[i]->seen == t->tick)
            t->all[kept++] = t->all[i];
        else
            remove_node(t, t->all[i]);
    }
    t->n = kept;
}

proc_state_t *proctable_next(proctable_t *t, size_t *pos)
{
    return *pos < t->n ? &t->all[(*pos)++]->s : NULL;
}

size_t proctable_count(const proctable_t *t)
{
    return t->n;
}
