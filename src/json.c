#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

#define JSON_INIT_CAP 256

void json_buf_init(json_buf_t *b, size_t max)
{
    memset(b, 0, sizeof(*b));
    b->max = max;
}

void json_buf_free(json_buf_t *b)
{
    if (b == NULL)
        return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int json_buf_reserve(json_buf_t *b, size_t extra)
{
    if (b->max == 0)
        return -1;
    if (b->len + extra + 1 <= b->cap)
        return 0;
    if (b->len + extra + 1 > b->max)
        return -1;

    size_t cap = b->cap == 0 ? JSON_INIT_CAP : b->cap;
    if (cap > b->max)
        cap = b->max;
    while (cap < b->len + extra + 1)
    {
        if (cap > b->max / 2)
        {
            cap = b->max;
            break;
        }
        cap *= 2;
    }
    if (cap < b->len + extra + 1)
        return -1;

    char *data = realloc(b->data, cap);
    if (data == NULL)
        return -1;

    b->data = data;
    b->cap = cap;
    return 0;
}

int json_buf_append_raw(json_buf_t *b, const char *s)
{
    size_t len = strlen(s);
    if (json_buf_reserve(b, len) < 0)
        return -1;

    memcpy(b->data + b->len, s, len);
    b->len += len;
    b->data[b->len] = '\0';
    return 0;
}

/* 返回 c 的 JSON 转义序列；普通字节写入 buf 后返回 buf */
static const char *escape_seq(unsigned char c, char *buf, size_t cap)
{
    switch (c)
    {
    case '"':
        return "\\\"";
    case '\\':
        return "\\\\";
    case '\b':
        return "\\b";
    case '\f':
        return "\\f";
    case '\n':
        return "\\n";
    case '\r':
        return "\\r";
    case '\t':
        return "\\t";
    default:
        break;
    }

    if (c < 0x20)
    {
        snprintf(buf, cap, "\\u%04x", (unsigned int)c);
        return buf;
    }

    buf[0] = (char)c;
    buf[1] = '\0';
    return buf;
}

int json_escape(const char *src, char *dst, size_t cap)
{
    if (cap == 0)
        return -1;

    size_t out = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++)
    {
        char buf[8];
        const char *seq = escape_seq(*p, buf, sizeof(buf));
        size_t len = strlen(seq);
        if (out + len + 1 > cap)
            return -1;
        memcpy(dst + out, seq, len);
        out += len;
    }

    dst[out] = '\0';
    return (int)out;
}

int json_buf_append_escaped(json_buf_t *b, const char *s)
{
    if (json_buf_append_raw(b, "\"") < 0)
        return -1;

    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++)
    {
        char buf[8];
        const char *seq = escape_seq(*p, buf, sizeof(buf));
        if (json_buf_append_raw(b, seq) < 0)
            return -1;
    }

    return json_buf_append_raw(b, "\"");
}

char *json_buf_take(json_buf_t *b)
{
    if (b->data == NULL)
    {
        if (json_buf_reserve(b, 0) < 0)
            return NULL;
        b->data[0] = '\0';
    }

    char *data = b->data;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    return data;
}
