#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

/* 状态码对应的原因短语 */
const char *http_status_text(int status);

/*
 * 把响应头写入 buf（不含 body）。
 * keep_alive 决定 Connection 头。
 * extra_headers 可为 NULL，否则需自带结尾的 CRLF，例如 "Allow: GET\r\n"。
 * 成功返回写入长度，失败（缓冲区不足）返回 -1。
 */
int http_format_header(char *buf, size_t cap, int status,
                       const char *content_type, size_t content_length,
                       int keep_alive, const char *extra_headers);

const char *get_content_type(const char *filename);

#endif
