#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

static void check(int cond, const char *msg)
{
    if (!cond)
    {
        fprintf(stderr, "json_test: FAIL: %s\n", msg);
        exit(1);
    }
}

int main(void)
{
    char out[128];

    int n = json_escape("a\"b\\c\n\t\x01中", out, sizeof(out));
    check(n == (int)strlen(out), "escape length");
    check(strcmp(out, "a\\\"b\\\\c\\n\\t\\u0001中") == 0, "escape output");

    check(json_escape("abc", out, 3) == -1, "escape small capacity");

    json_buf_t b;
    json_buf_init(&b, 1024);
    check(json_buf_append_raw(&b, "[") == 0, "append [");
    check(json_buf_append_escaped(&b, "a\"b") == 0, "append escaped");
    check(json_buf_append_raw(&b, "]") == 0, "append ]");

    char *s = json_buf_take(&b);
    check(s != NULL, "take");
    check(strcmp(s, "[\"a\\\"b\"]") == 0, "builder output");
    free(s);
    json_buf_free(&b);

    json_buf_init(&b, 8);
    check(json_buf_append_raw(&b, "12345") == 0, "growth append");
    check(json_buf_append_raw(&b, "678") == -1, "max limit");
    json_buf_free(&b);

    json_buf_init(&b, 4);
    s = json_buf_take(&b);
    check(s != NULL && strcmp(s, "") == 0, "empty take");
    free(s);
    json_buf_free(&b);

    puts("json_test: OK");
    return 0;
}
