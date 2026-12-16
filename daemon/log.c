/* daemon/log.c: see log.h. */
#include "log.h"

#include <errno.h> /* program_invocation_short_name */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

char *log_json_escape(char *dst, size_t cap, const char *src)
{
    size_t used = 0;
    for (; *src != '\0'; src++) {
        unsigned char c = (unsigned char)*src;
        char piece[8];
        if (c == '"' || c == '\\')
            snprintf(piece, sizeof(piece), "\\%c", c);
        else if (c < 0x20 || c > 0x7e)
            snprintf(piece, sizeof(piece), "\\u%04x", c);
        else
            snprintf(piece, sizeof(piece), "%c", c);
        size_t len = strlen(piece);
        if (used + len >= cap)
            break;
        memcpy(dst + used, piece, len);
        used += len;
    }
    dst[used] = '\0';
    return dst;
}

void log_error(int err, pid_t pid, const char *fmt, ...)
{
    char what[256], reason[128], text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(what, sizeof(what), fmt, args);
    va_end(args);

    log_json_escape(text, sizeof(text), what);
    /* strerror_r, not strerror: the daemon's threads (Ch4) may log at the same time. Each message
     * is a single fprintf call, and stdio locks the stream for the length of one call. */
    const char *why = strerror_r(err, reason, sizeof(reason));
    if (pid > 0)
        fprintf(stderr, "{\"error\":\"%s: %s\",\"errno\":%d,\"pid\":%d}\n", text, why, err,
                (int)pid);
    else
        fprintf(stderr, "{\"error\":\"%s: %s\",\"errno\":%d}\n", text, why, err);
}

void log_info(const char *fmt, ...)
{
    char what[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(what, sizeof(what), fmt, args);
    va_end(args);
    fprintf(stderr, "%s: %s\n", program_invocation_short_name, what);
}
