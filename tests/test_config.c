/* tests/test_config.c: config/headroom.conf. Run from the top of the repository. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "test.h"

static bool same_list(const name_list_t *a, const name_list_t *b)
{
    bool same = a->n == b->n;
    for (size_t i = 0; same && i < a->n; i++)
        same = strcmp(a->pattern[i], b->pattern[i]) == 0;
    return same;
}

/* The deny list protects the desktop, so it must be the same with and without the file. */
static void test_file_agrees_with_the_defaults(void)
{
    config_t a, b;
    CHECK(config_defaults(&a) && config_defaults(&b));
    CHECK(config_read(&b, "config/headroom.conf"));
    CHECK(a.period_ms == b.period_ms && a.alpha == b.alpha);
    CHECK(a.batch_runnable_pct == b.batch_runnable_pct && a.batch_burst_ms == b.batch_burst_ms);
    CHECK(a.batch_max_vol_ratio == b.batch_max_vol_ratio);
    CHECK(a.io_d_state_pct == b.io_d_state_pct);
    CHECK(a.idle_cpu_pct == b.idle_cpu_pct && a.idle_after_s == b.idle_after_s);
    CHECK(a.confirm_samples == b.confirm_samples);
    CHECK(a.spawner_credits == b.spawner_credits && a.spawner_window_s == b.spawner_window_s);
    CHECK(a.fg_nice == b.fg_nice && a.batch_nice == b.batch_nice);
    CHECK(a.batch_policy == b.batch_policy && a.batch_weight == b.batch_weight);
    CHECK(a.reserve_core == b.reserve_core);
    CHECK(a.deny.n > 20 && same_list(&a.deny, &b.deny));
    CHECK(a.spawner_never.n > 5 && same_list(&a.spawner_never, &b.spawner_never));
    config_free(&a);
    config_free(&b);
}

/* Reads a file with this text on top of the defaults. */
static bool read_text(config_t *cfg, const char *text)
{
    char path[] = "/tmp/hr_test_config_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) && close(fd) == 0);
    CHECK(config_defaults(cfg));
    bool ok = config_read(cfg, path);
    unlink(path);
    return ok;
}

static void test_values(void)
{
    config_t cfg;
    CHECK(read_text(&cfg, "# a comment\n\n  alpha=0.25   # another one\nperiod_ms\t=  100\n"
                          "deny = foo*  bar\ndeny = baz\nidle_after_s = 2.5"));
    CHECK(cfg.alpha == 0.25 && cfg.period_ms == 100 && cfg.idle_after_s == 2.5);
    CHECK(cfg.batch_burst_ms == 8); /* not in the file */
    CHECK(cfg.deny.n == 3);         /* the first line replaces the defaults, the second adds */
    CHECK(name_list_has(&cfg.deny, "foobar") && name_list_has(&cfg.deny, "baz"));
    CHECK(!name_list_has(&cfg.deny, "bazaar") && !name_list_has(&cfg.deny, "Xorg"));
    CHECK(name_list_has(&cfg.spawner_never, "bash")); /* that list is still the default */
    config_free(&cfg);

    CHECK(read_text(&cfg, "deny =\n")); /* an empty list is allowed: deny nothing */
    CHECK(cfg.deny.n == 0 && !name_list_has(&cfg.deny, ""));
    config_free(&cfg);
}

static void test_mistakes(void)
{
    static const char *const wrong[] = {
        "alpha",
        "alpha = ",
        "alpha = fast",
        "alpha = 0",
        "alpha = 1.5",
        "alpha = 0.5x",
        "period_ms = 2.5",
        "period_ms = 1",
        "alpha = nan",
        "colour = red",
        "= 5",
        "confirm_samples = 0",
        "spawner_credits = 9",
    };
    config_t cfg;
    fputs("  (messages about mistakes in a file are expected here)\n", stderr);
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        CHECK(!read_text(&cfg, wrong[i]));
        config_free(&cfg);
    }
    CHECK(config_defaults(&cfg));
    CHECK(!config_read(&cfg, "/nonexistent.conf"));
    config_free(&cfg);
}

int main(void)
{
    test_file_agrees_with_the_defaults();
    test_values();
    test_mistakes();
    return test_summary("test_config");
}
