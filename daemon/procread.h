/*
 * daemon/procread.h: reads one process from /proc, with all its threads.
 *
 * Ch3 (processes): /proc/[pid]/stat, schedstat and status show the scheduling part of a process's
 * PCB as text.
 * Ch4 (threads): the kernel schedules threads, not processes, and schedstat and status describe
 * only the main thread. A process whose main thread sleeps while four others compute would look
 * idle, so the counters are summed over all the threads in /proc/[pid]/task.
 *
 * Reading is kept cheap in three ways: the CPU-time clock of a process tells with one system call
 * whether it ran at all; threads are listed again only when their number changes or one of them has
 * exited; and the files of a process that is read on every tick stay open.
 */
#ifndef HR_PROCREAD_H
#define HR_PROCREAD_H

#include <dirent.h>
#include <time.h>

#include "hr_types.h"

/*
 * Reads the CPU time that all threads of a process have used so far, in ns. *clk is per-process
 * storage, 0 at the first call. Returns 0 or an errno value.
 */
typedef int (*cpu_time_fn)(pid_t pid, clockid_t *clk, unsigned long long *ns);

/* The counters of one thread, or the sum over several. */
typedef struct {
    unsigned long long run_ns, wait_ns, slices, vol_cs, nonvol_cs;
} counts_t;

typedef struct {
    pid_t tid;
    counts_t c;                  /* at the last reading */
    int schedstat_fd, status_fd; /* -1: not open */
} thread_rec_t;

/* What is remembered about a process between readings. s is first: lists are searched by s.pid. */
typedef struct {
    proc_sample_t s; /* the last full reading */
    bool kthread;
    clockid_t clk;                  /* its CPU-time clock */
    unsigned long long full_cpu_ns; /* CPU time at the last full reading */
    unsigned streak;                /* full readings since it was last skipped */
    unsigned quiet;                 /* how often it was skipped since it last ran */
    int stat_fd;                    /* -1: not open */
    thread_rec_t *threads;
    size_t n_threads;
    counts_t exited; /* what threads that have exited did, as far as we saw it */
} proc_rec_t;

#define PROC_REC_EMPTY ((proc_rec_t){.stat_fd = -1})

/*
 * Moves a record: the threads and the open files now belong to the result. *from keeps only its
 * numbers, so a list that is sorted by PID stays sorted.
 */
proc_rec_t procread_take(proc_rec_t *from);

typedef struct {
    int proc_fd; /* /proc; all paths are relative to it */
    cpu_time_fn cpu_time;
    int open_files, max_open_files; /* files of processes */
    int logged_errors;
    char buf[32768]; /* text of the file read last */
} reader_t;

/* root is "/proc" and cpu_time is NULL, except in tests. Returns false with errno set. */
bool procread_init(reader_t *r, const char *root, cpu_time_fn cpu_time);
void procread_done(reader_t *r);

/* Reads an open file from its start into r->buf. Returns false with errno set. */
bool procread_text(reader_t *r, int fd);

/* Reads only /proc/[pid]/stat, without a reader. Returns false if the process is gone. */
bool procread_stat(pid_t pid, proc_sample_t *out);

/* Opens a directory below /proc for procread_next_id(). Returns NULL (logged) if that fails. */
DIR *procread_list(reader_t *r, const char *path);

/* The next PID or TID in the directory, 0 at the end. Other names are skipped. */
pid_t procread_next_id(reader_t *r, DIR *dir);

/*
 * Has the process used at least min_ns of CPU time since its last full reading? Also true if it is
 * gone or its PID has a new owner, so that a full reading finds that out. Updates p->s.cpu_ns.
 */
bool procread_used_cpu(reader_t *r, proc_rec_t *p, unsigned long long min_ns);

/*
 * Reads a process in full. *p is PROC_REC_EMPTY for a new one. If the PID has a new owner, *p
 * starts from zero. Returns false if the process is gone; the caller then calls procread_forget().
 */
bool procread_full(reader_t *r, proc_rec_t *p, pid_t pid);

/* The process has hardly run and is not read in this tick: closes its files. */
void procread_skip(reader_t *r, proc_rec_t *p);

/* Frees what *p holds and makes it empty. */
void procread_forget(reader_t *r, proc_rec_t *p);

#endif /* HR_PROCREAD_H */
