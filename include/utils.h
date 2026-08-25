#ifndef UTILS_H
#define UTILS_H

#include <stddef.h>
#include <sys/types.h>

void set_nonblocking(int fd);
void log_access(const char *method, const char *path, int status, size_t size);

#endif