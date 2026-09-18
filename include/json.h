#ifndef JSON_H
#define JSON_H

#include <stddef.h>

typedef struct
{
    char *data;
    size_t len;
    size_t cap;
    size_t max;
} json_buf_t;

void json_buf_init(json_buf_t *b, size_t max);
void json_buf_free(json_buf_t *b);

/* 追加原始片段，失败（超过上限/内存不足）返回 -1 */
int json_buf_append_raw(json_buf_t *b, const char *s);

/* 追加带双引号、已转义的 JSON 字符串 */
int json_buf_append_escaped(json_buf_t *b, const char *s);

/* 取出 NUL 结尾的字符串，所有权交给调用方 */
char *json_buf_take(json_buf_t *b);

/* 转义 src 到 dst，返回长度；容量不足返回 -1 */
int json_escape(const char *src, char *dst, size_t cap);

#endif
