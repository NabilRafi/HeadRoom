/*
 * daemon/log.h: logging to stderr, so that stdout carries nothing but results.
 *
 * Errors are one JSON object per line, {"error":"...","errno":3,"pid":123}, which the GUI can read
 * (ARCHITECTURE section 6). Other messages are plain text.
 */
#ifndef HR_LOG_H
#define HR_LOG_H

#include <stddef.h>
#include <sys/types.h>

/* Logs a failed system call: the message, then strerror(err). pid = 0 when no process is involved.
 */
void log_error(int err, pid_t pid, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* Logs a plain message. */
void log_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/*
 * Writes src as the inside of a JSON string (no surrounding quotes) into dst and returns dst.
 * A process may call itself anything, so quotes, backslashes and control characters are escaped,
 * and bytes above 0x7e become \u00XX: every byte string gives valid JSON on a single line. (The GUI
 * turns \u00XX back into bytes and decodes them as UTF-8.) Output that does not fit is cut off
 * between two characters.
 */
char *log_json_escape(char *dst, size_t cap, const char *src);

#endif /* HR_LOG_H */
