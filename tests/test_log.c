/*
 * tests/test_log.c: JSON escaping. Process names are chosen by the processes, so a hostile name
 * must not be able to end a JSON string early or start a new line in the daemon's output.
 */
#include <string.h>

#include "log.h"
#include "test.h"

static int escapes_to(const char *src, const char *expected)
{
    char buf[128];
    return strcmp(log_json_escape(buf, sizeof(buf), src), expected) == 0;
}

int main(void)
{
    CHECK(escapes_to("firefox", "firefox"));
    CHECK(escapes_to("", ""));
    CHECK(escapes_to("a\"b\\c", "a\\\"b\\\\c"));
    CHECK(escapes_to("x\n{\"pid\":1}", "x\\u000a{\\\"pid\\\":1}"));
    CHECK(escapes_to("\x1b[31m\x7f", "\\u001b[31m\\u007f"));
    CHECK(escapes_to("caf\xc3\xa9", "caf\\u00c3\\u00a9")); /* valid UTF-8 ... */
    CHECK(escapes_to("caf\xc3", "caf\\u00c3"));            /* ... and cut in the middle */

    /* Too long for the buffer: cut between two escapes, and always terminated. */
    char small[8];
    CHECK(strcmp(log_json_escape(small, sizeof(small), "ab\n\n"), "ab") == 0);
    CHECK(strcmp(log_json_escape(small, sizeof(small), "abcdefghij"), "abcdefg") == 0);
    CHECK(strcmp(log_json_escape(small, 1, "abc"), "") == 0);
    return test_summary("test_log");
}
