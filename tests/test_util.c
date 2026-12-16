/* tests/test_util.c: the small helpers. */
#include <stdlib.h>

#include "test.h"
#include "util.h"

static void test_parse_int(void)
{
    int v = -1;
    CHECK(parse_int("200", 10, 1000, &v) && v == 200);
    CHECK(parse_int("-5", -20, 19, &v) && v == -5);
    CHECK(parse_int("10", 10, 10, &v) && v == 10);
    const char *const bad[] = {"",    " ", "abc",  "12x", "12 ",
                               "1.5", "9", "1001", "-1",  "99999999999999999999"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        v = 77;
        CHECK(!parse_int(bad[i], 10, 1000, &v) && v == 77);
    }
}

static void test_grow(void)
{
    size_t cap = 0;
    int *v = NULL;
    for (size_t n = 0; n < 1000; n++) {
        int *bigger = grow(v, &cap, n + 1, sizeof(*v));
        CHECK(bigger != NULL && cap >= n + 1);
        if (bigger == NULL)
            break;
        v = bigger;
        v[n] = (int)n;
    }
    for (int i = 0; i < 1000; i++)
        CHECK(v[i] == i);
    size_t before = cap;
    CHECK(grow(v, &cap, 5, sizeof(*v)) == v && cap == before); /* there is room already */
    free(v);
}

int main(void)
{
    test_parse_int();
    test_grow();
    CHECK(now_s(CLOCK_MONOTONIC) > 0);
    return test_summary("test_util");
}
