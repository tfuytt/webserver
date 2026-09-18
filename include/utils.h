#ifndef UTILS_H
#define UTILS_H

#include <stddef.h>
#include <sys/types.h>

void set_nonblocking(int fd);

/* 打开访问日志；max_bytes=0 表示不轮转。失败返回 -1（日志变为 no-op）。 */
int log_init(const char *path, size_t max_bytes);
void log_close(void);

void log_access(const char *client_ip, const char *method,
                const char *target, int status, size_t size);

#endif
