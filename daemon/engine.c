/* daemon/engine.c: see engine.h. */
#include "engine.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

#include "classifier.h"
#include "ipc.h"
#include "log.h"
#include "policy.h"
#include "ringbuf.h"
#include "sampler.h"
#include "schedctl.h"
#include "util.h"

#define OVERHEAD_EVERY_S 5 /* the cost of the daemon is an average over this time */
#define QUIET_TICKS 3      /* so many snapshots without a change: everything is restored */
#define MAX_ROUNDS 20

typedef struct {
    const config_t *cfg;
    engine_options_t
        opt; /* opt.dry_run says what is the case now, controls.dry_run what is wanted */
    double start;
    pthread_t thread[3];
    int n_threads;
    atomic_bool failed;

    /* shared by the threads */
    ringbuf_t ring;
    controls_t controls;

    /* Only the sampler thread uses these, and main before it starts and after it has ended. */
    sampler_t *sampler;
    snapshot_t sampled;

    /* The same for the policy thread. */
    snapshot_t current;
    classifier_t *classifier;
    policy_t *policy;
    int quiet;
    stream_t stream;
    double cost_t, cost_cpu, overhead_pct; /* the cost of the daemon was last looked at then */
} engine_t;

/* ---- signals ---- */

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

/*
 * Ctrl+C, Ctrl+\, kill, or the terminal has been closed: these signals end the daemon, but only
 * after it has cleaned up. They are blocked in every thread. Only main lets them in, and only while
 * it waits with the mask *waiting. So the handler never interrupts anything (Ch4: a signal goes to
 * any thread that does not block it), and the clean-up cannot be interrupted either.
 *
 * SIGPIPE means that nobody reads the output any more, as in "headroomd --verbose 2>&1 | head". It
 * must not end the daemon, because then nothing would be cleaned up.
 */
static bool catch_signals(sigset_t *waiting)
{
    static const int ending[] = {SIGINT, SIGQUIT, SIGTERM, SIGHUP};
    struct sigaction action = {.sa_handler = on_signal}, ignore = {.sa_handler = SIG_IGN};
    sigset_t blocked;
    sigemptyset(&action.sa_mask);
    sigemptyset(&ignore.sa_mask);
    sigemptyset(&blocked);
    bool ok = sigaction(SIGPIPE, &ignore, NULL) == 0;
    for (size_t i = 0; ok && i < sizeof(ending) / sizeof(ending[0]); i++) {
        sigaddset(&blocked, ending[i]);
        ok = sigaction(ending[i], &action, NULL) == 0;
    }
    int err = ok ? pthread_sigmask(SIG_BLOCK, &blocked, waiting) : errno;
    if (err != 0)
        log_error(err, 0, "cannot catch signals");
    for (size_t i = 0; i < sizeof(ending) / sizeof(ending[0]); i++)
        sigdelset(waiting, ending[i]);
    return err == 0;
}

/* Called by a thread that wants the daemon to end: main waits for this signal. */
static void end_daemon(void)
{
    if (kill(getpid(), SIGTERM) != 0)
        log_error(errno, 0, "cannot end the daemon");
}

/* ---- sampler thread ---- */

/* Ch6: the producer. It takes one snapshot per period, however long the others need. */
static void *sampler_main(void *arg)
{
    engine_t *e = arg;
    struct timespec deadline;
    int err = 0;
    allow_cancel(false);
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    while (err == 0 || err == EINTR) {
        const int period_ms = atomic_load(&e->controls.period_ms);
        sampler_set_period(e->sampler, period_ms);
        if (e->opt.json) /* only the GUI shows the load of the CPUs; once a second is enough */
            sampler_load_every(e->sampler, period_ms < 1000 ? 1000UL / (unsigned)period_ms : 1);
        if (sampler_sample(e->sampler, &e->sampled) == 0) {
            const struct timespec next = time_add_ms(deadline, period_ms);
            ringbuf_put(&e->ring, &e->sampled, &next);
        }
        allow_cancel(true);
        err = sampler_wait(&deadline, period_ms);
        allow_cancel(false);
    }
    log_error(err, 0, "cannot wait for the next sample");
    atomic_store(&e->failed, true);
    end_daemon();
    return NULL;
}

/* ---- policy thread ---- */

/* --verbose: says which processes have got another class in this tick, and why. */
static void log_changes(proctable_t *table, double uptime_s)
{
    const proc_state_t *st;
    for (size_t pos = 0; (st = proctable_next(table, &pos)) != NULL;)
        if (st->changed)
            log_info("%.1f s: pid %d (%s) %s -> %s: got %.0f%% of a CPU, wanted %.0f%%, burst "
                     "%.2f ms, %.0f%% of switches voluntary",
                     uptime_s, (int)st->last.pid, st->last.comm, class_name(st->prev_cls),
                     class_name(st->cls), st->cpu_share * 100, st->run_share * 100,
                     st->tau_burst_ms, st->vol_ratio * 100);
}

/* The CPU time that all threads of the daemon have used so far, in seconds. */
static double cpu_time_used(void)
{
    struct rusage used;
    if (getrusage(RUSAGE_SELF, &used) != 0) {
        log_error(errno, 0, "cannot read the CPU time of the daemon");
        return 0;
    }
    return (double)(used.ru_utime.tv_sec + used.ru_stime.tv_sec) +
           (double)(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1e6;
}

static void update_overhead(engine_t *e, double now)
{
    if (now - e->cost_t < OVERHEAD_EVERY_S)
        return;
    double cpu = cpu_time_used();
    e->overhead_pct = 100 * (cpu - e->cost_cpu) / (now - e->cost_t);
    e->cost_cpu = cpu;
    e->cost_t = now;
}

/* Tells the GUI about the snapshot. If that is not possible any more, the daemon has to end. */
static void publish(engine_t *e)
{
    if (e->stream.fd < 0)
        return;
    update_overhead(e, e->current.t_mono);
    const status_t status = {.full_mode = policy_full_mode(e->policy),
                             .enabled = atomic_load(&e->controls.enabled),
                             .dry_run = e->opt.dry_run,
                             .fg_pid = atomic_load(&e->controls.fg_pid),
                             .reserved_cpu = policy_reserved_cpu(e->policy),
                             .overhead_pct = e->overhead_pct,
                             .dropped = ringbuf_dropped(&e->ring),
                             .changes = schedctl_count()};
    int err = stream_write(&e->stream, &status, &e->current, classifier_table(e->classifier));
    if (err == 0)
        return;
    if (err == EPIPE) {
        log_info("nobody reads the output any more");
    } else {
        log_error(err, 0, "cannot write to stdout");
        atomic_store(&e->failed, true);
    }
    stream_close(&e->stream);
    end_daemon();
}

static policy_t *new_policy(const engine_t *e)
{
    const policy_options_t opt = {.dry_run = e->opt.dry_run,
                                  .verbose = e->opt.verbose,
                                  .no_cgroup = e->opt.no_cgroup,
                                  .reserve_core = e->cfg->reserve_core != 0};
    return policy_new(e->cfg, &opt, classifier_table(e->classifier));
}

/*
 * Switches between a dry run and the real thing. A dry run has no lock, no cgroup and no state
 * file, so this takes a new policy engine, and the old one has restored everything before.
 */
static void replace_policy(engine_t *e)
{
    policy_free(e->policy);
    e->opt.dry_run = !e->opt.dry_run;
    e->policy = new_policy(e);
    if (e->policy == NULL && !e->opt.dry_run) {
        log_info("nothing can be changed, so the dry run goes on");
        e->opt.dry_run = true;
        atomic_store(&e->controls.dry_run, true);
        e->policy = new_policy(e);
    }
    if (e->policy == NULL) {
        atomic_store(&e->failed, true);
        end_daemon();
    }
}

static void handle_snapshot(engine_t *e)
{
    const pid_t fg_pid = atomic_load(&e->controls.fg_pid);
    const bool switching = atomic_load(&e->controls.dry_run) != e->opt.dry_run;
    const bool enabled = atomic_load(&e->controls.enabled) && !switching;
    if (e->policy == NULL || !classifier_tick(e->classifier, &e->current, fg_pid))
        return;
    if (e->opt.verbose)
        log_changes(classifier_table(e->classifier), e->current.t_mono - e->start);
    policy_tick(e->policy, &e->current, fg_pid, enabled);
    if (e->opt.json)
        publish(e);
    e->quiet = switching && policy_changed(e->policy) == 0 ? e->quiet + 1 : 0;
    if (e->quiet == QUIET_TICKS)
        replace_policy(e);
}

/* Ch6: the consumer. What the daemon knows about the processes belongs to this thread alone. */
static void *policy_main(void *arg)
{
    engine_t *e = arg;
    allow_cancel(false);
    while (ringbuf_take(&e->ring, &e->current))
        handle_snapshot(e);
    return NULL;
}

/* ---- IPC thread ---- */

/* The end of the input means that the GUI is gone, even if it has crashed. */
static void *ipc_main(void *arg)
{
    engine_t *e = arg;
    allow_cancel(false);
    ipc_read_commands(STDIN_FILENO, &e->controls);
    end_daemon();
    return NULL;
}

/* ---- main thread ---- */

static bool start_thread(engine_t *e, const char *name, void *(*run)(void *))
{
    pthread_t *thread = &e->thread[e->n_threads];
    int err = pthread_create(thread, NULL, run, e);
    if (err != 0) {
        log_error(err, 0, "cannot start the %s thread", name);
        return false;
    }
    e->n_threads++;
    (void)pthread_setname_np(*thread, name); /* only for the eye: ps -T, top -H */
    return true;
}

/*
 * The policy thread ends when the buffer is closed. The other two can be waiting for the next
 * sample or the next command, so they are cancelled. (The policy thread as well, because it waits
 * for the reader of its output if that is a terminal that has been stopped with Ctrl+S.)
 */
static void stop_threads(engine_t *e)
{
    ringbuf_close(&e->ring);
    for (int i = 0; i < e->n_threads; i++)
        pthread_cancel(e->thread[i]);
    for (int i = 0; i < e->n_threads; i++)
        pthread_join(e->thread[i], NULL);
}

static bool open_engine(engine_t *e)
{
    e->sampler = sampler_new("/proc", e->cfg->period_ms, NULL);
    e->classifier = classifier_new(e->cfg, getpid());
    if (e->sampler == NULL || e->classifier == NULL)
        return false;
    sampler_load_every(e->sampler, 0);
    stream_open(&e->stream, STDOUT_FILENO);
    e->policy = new_policy(e);
    return e->policy != NULL;
}

static void close_engine(engine_t *e)
{
    policy_free(e->policy);
    classifier_free(e->classifier);
    sampler_free(e->sampler);
    stream_close(&e->stream);
    snapshot_free(&e->current);
    snapshot_free(&e->sampled);
    ringbuf_destroy(&e->ring);
}

static void say_hello(const engine_t *e)
{
    const char *mode = policy_full_mode(e->policy)
                           ? "full mode"
                           : "user mode: can only lower the priority of your own processes, and "
                             "cannot raise it again";
    log_info("%s%s%s", mode, e->opt.dry_run ? "; dry run: nothing is changed" : "",
             e->opt.json ? "" : "; Ctrl+C ends it");
}

static void report_cost(const engine_t *e)
{
    double seconds = now_s(CLOCK_MONOTONIC) - e->start;
    log_info("ran for %.1f s, used %.2f%% of one CPU, made %lu system calls to change priorities",
             seconds, 100 * cpu_time_used() / seconds, schedctl_count());
}

/*
 * Gives every process its own settings back. Processes that were forked in the meantime show up in
 * the next samples, so this goes on until a few in a row have brought nothing new.
 */
static bool take_back(engine_t *e)
{
    if (e->policy == NULL)
        return false;
    size_t changed = policy_changed(e->policy);
    policy_tick(e->policy, &e->current, 0, false);
    sampler_load_every(e->sampler, 0);
    for (int round = 0, quiet = 0; round < MAX_ROUNDS && quiet < QUIET_TICKS; round++) {
        bool ok = sampler_sample(e->sampler, &e->current) == 0 &&
                  classifier_tick(e->classifier, &e->current, 0);
        policy_tick(e->policy, &e->current, 0, false);
        quiet = ok && policy_changed(e->policy) == 0 ? quiet + 1 : 0;
    }
    size_t left = policy_changed(e->policy);
    if (changed > 0 && !e->opt.dry_run)
        log_info("gave %zu processes their own settings back", changed - left);
    return left == 0;
}

/* Returns true if all went well. */
static bool run(engine_t *e, const sigset_t *waiting)
{
    say_hello(e);
    bool ok = start_thread(e, "hr-sampler", sampler_main) &&
              start_thread(e, "hr-policy", policy_main) &&
              (!e->opt.json || start_thread(e, "hr-ipc", ipc_main));
    while (ok && !stop)
        sigsuspend(waiting);
    stop_threads(e);
    report_cost(e);
    return take_back(e) && ok && !atomic_load(&e->failed);
}

int engine_run(const config_t *cfg, const engine_options_t *opt)
{
    engine_t e = {.cfg = cfg, .opt = *opt, .overhead_pct = -1};
    sigset_t waiting;
    e.start = e.cost_t = now_s(CLOCK_MONOTONIC);
    atomic_init(&e.controls.enabled, !opt->disabled);
    atomic_init(&e.controls.dry_run, opt->dry_run);
    atomic_init(&e.controls.fg_pid, opt->fg_pid);
    atomic_init(&e.controls.period_ms, cfg->period_ms);
    if (!catch_signals(&waiting) || !ringbuf_init(&e.ring))
        return 1;
    bool ok = open_engine(&e) && run(&e, &waiting);
    close_engine(&e);
    return ok ? 0 : 1;
}

int engine_restore(const config_t *cfg)
{
    sigset_t waiting;
    return catch_signals(&waiting) && policy_restore(cfg) ? 0 : 1;
}
