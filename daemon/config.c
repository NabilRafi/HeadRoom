/* daemon/config.c: see config.h. */
#include "config.h"

#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

/* Keep in step with config/headroom.conf; tests/test_config.c compares them. */
static const char default_deny[] =
    "systemd* init dbus-* polkitd sshd* login sudo su pkexec agetty getty "
    "Xorg Xwayland lightdm* gdm* sddm* gnome-shell gnome-session* mutter* kwin* plasmashell "
    "xfwm4 xfce4-session xfce4-panel xfdesktop xfsettingsd wrapper-2.0 xiccd "
    "pipewire* wireplumber pulseaudio rtkit-daemon "
    "NetworkManager wpa_supplicant ModemManager udisksd upowerd";
static const char default_spawner_never[] =
    "bash zsh fish ksh tcsh tmux* screen "
    "xfce4-terminal xterm gnome-terminal* kgx konsole kitty alacritty wezterm* terminator "
    "python3 python ipython*";

/* ---- lists of names ---- */

static void clear_list(name_list_t *list)
{
    for (size_t i = 0; i < list->n; i++)
        free(list->pattern[i]);
    free(list->pattern);
    *list = (name_list_t){0};
}

static bool add_name(name_list_t *list, const char *name)
{
    char **bigger = realloc(list->pattern, (list->n + 1) * sizeof(*bigger));
    if (bigger == NULL)
        return false;
    list->pattern = bigger;
    list->pattern[list->n] = strdup(name);
    return list->pattern[list->n] != NULL && ++list->n > 0;
}

/* Adds the names in text, which are separated by blanks. */
static bool add_names(name_list_t *list, const char *text)
{
    char *copy = strdup(text), *rest = copy;
    bool ok = copy != NULL;
    for (char *name; ok && (name = strsep(&rest, " \t")) != NULL;)
        if (*name != '\0')
            ok = add_name(list, name);
    free(copy);
    return ok;
}

bool name_list_has(const name_list_t *list, const char *name)
{
    for (size_t i = 0; i < list->n; i++)
        if (fnmatch(list->pattern[i], name, 0) == 0)
            return true;
    return false;
}

/* ---- settings ---- */

bool config_defaults(config_t *cfg)
{
    *cfg = (config_t){
        .period_ms = 200,
        .alpha = 0.5,
        .batch_runnable_pct = 60,
        .batch_burst_ms = 8,
        .batch_max_vol_ratio = 0.5,
        .io_d_state_pct = 30,
        .idle_cpu_pct = 1,
        .idle_after_s = 5,
        .confirm_samples = 3,
        .spawner_credits = 3,
        .spawner_window_s = 5,
        .fg_nice = -5,
        .batch_nice = 10,
        .batch_policy = 1,
        .batch_weight = 10,
        .reserve_core = 0,
    };
    if (add_names(&cfg->deny, default_deny) &&
        add_names(&cfg->spawner_never, default_spawner_never))
        return true;
    log_error(errno, 0, "no memory for the configuration");
    config_free(cfg);
    return false;
}

void config_free(config_t *cfg)
{
    clear_list(&cfg->deny);
    clear_list(&cfg->spawner_never);
}

/* One setting: its name, where its value goes, and the values that make sense. */
typedef struct {
    const char *key;
    double *number; /* one of these three */
    int *whole;
    name_list_t *names;
    double min, max;
    bool replaced; /* names: the built-in list has made room for the one in the file */
} setting_t;

static bool set_number(const setting_t *s, const char *value)
{
    char *end;
    errno = 0;
    double v = strtod(value, &end);
    if (end == value || *end != '\0' || errno != 0 || !(v >= s->min && v <= s->max))
        return false;
    if (s->whole != NULL && v != (double)(int)v)
        return false;
    if (s->whole != NULL)
        *s->whole = (int)v;
    else
        *s->number = v;
    return true;
}

static bool set_value(setting_t *s, const char *value)
{
    if (s->names == NULL)
        return set_number(s, value);
    if (!s->replaced)
        clear_list(s->names);
    s->replaced = true;
    return add_names(s->names, value);
}

/* Cuts blanks off both ends. */
static char *trim(char *s)
{
    s += strspn(s, " \t\r\n");
    size_t n = strlen(s);
    while (n > 0 && strchr(" \t\r\n", s[n - 1]) != NULL)
        n--;
    s[n] = '\0';
    return s;
}

/* Handles one line. Returns NULL, or what is wrong with it. */
static const char *read_line(char *line, setting_t *settings, size_t n)
{
    line[strcspn(line, "#")] = '\0';
    char *key = trim(line);
    if (*key == '\0')
        return NULL;
    char *value = strchr(key, '=');
    if (value == NULL)
        return "expected key = value";
    *value++ = '\0';
    key = trim(key);
    for (size_t i = 0; i < n; i++)
        if (strcmp(settings[i].key, key) == 0)
            return set_value(&settings[i], trim(value)) ? NULL : "this value is not allowed";
    return "unknown key";
}

bool config_read(config_t *cfg, const char *path)
{
    setting_t settings[] = {
        {.key = "period_ms", .whole = &cfg->period_ms, .min = MIN_PERIOD_MS, .max = MAX_PERIOD_MS},
        {.key = "alpha", .number = &cfg->alpha, .min = 0.01, .max = 1},
        {.key = "batch_runnable_pct", .number = &cfg->batch_runnable_pct, .min = 1, .max = 100},
        {.key = "batch_burst_ms", .number = &cfg->batch_burst_ms, .min = 0.1, .max = 10000},
        {.key = "batch_max_vol_ratio", .number = &cfg->batch_max_vol_ratio, .min = 0, .max = 1},
        {.key = "io_d_state_pct", .number = &cfg->io_d_state_pct, .min = 1, .max = 100},
        {.key = "idle_cpu_pct", .number = &cfg->idle_cpu_pct, .min = 0, .max = 100},
        {.key = "idle_after_s", .number = &cfg->idle_after_s, .min = 0, .max = 3600},
        {.key = "confirm_samples", .whole = &cfg->confirm_samples, .min = 1, .max = 100},
        {.key = "spawner_credits", .whole = &cfg->spawner_credits, .min = 1, .max = 8},
        {.key = "spawner_window_s", .number = &cfg->spawner_window_s, .min = 0.1, .max = 3600},
        {.key = "fg_nice", .whole = &cfg->fg_nice, .min = -19, .max = 0},
        {.key = "batch_nice", .whole = &cfg->batch_nice, .min = 0, .max = 19},
        {.key = "batch_policy", .whole = &cfg->batch_policy, .min = 0, .max = 1},
        {.key = "batch_weight", .whole = &cfg->batch_weight, .min = 1, .max = 100},
        {.key = "reserve_core", .whole = &cfg->reserve_core, .min = 0, .max = 1},
        {.key = "deny", .names = &cfg->deny},
        {.key = "spawner_never", .names = &cfg->spawner_never},
    };
    FILE *f = fopen(path, "re");
    if (f == NULL) {
        log_error(errno, 0, "cannot read %s", path);
        return false;
    }
    char *line = NULL;
    size_t cap = 0;
    bool ok = true;
    for (int number = 1; getline(&line, &cap, f) != -1; number++) {
        const char *wrong = read_line(line, settings, sizeof(settings) / sizeof(settings[0]));
        if (wrong != NULL) {
            log_info("%s:%d: %s", path, number, wrong);
            ok = false;
        }
    }
    if (ferror(f)) {
        log_error(errno, 0, "cannot read %s", path);
        ok = false;
    }
    free(line);
    fclose(f); /* read-only: nothing to lose */
    return ok;
}
