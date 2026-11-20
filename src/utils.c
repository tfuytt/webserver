#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <limits.h>
#include <sys/stat.h>

#include "utils.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int g_log_fd = -1;
static char g_log_path[PATH_MAX];
static size_t g_log_bytes;
static size_t g_log_max;

void set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int log_open(void)
{
    g_log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (g_log_fd < 0)
        return -1;

    struct stat st;
    if (fstat(g_log_fd, &st) == 0 && st.st_size > 0)
        g_log_bytes = (size_t)st.st_size;
    else
        g_log_bytes = 0;

    return 0;
}

int log_init(const char *path, size_t max_bytes)
{
    size_t len = strlen(path);
    if (len >= sizeof(g_log_path))
        return -1;

    memcpy(g_log_path, path, len + 1);
    g_log_max = max_bytes;
    g_log_bytes = 0;

    if (log_open() < 0)
    {
        perror("open access log");
        return -1;
    }

    return 0;
}

static void log_rotate(void)
{
    char old_path[PATH_MAX + 8];
    int n = snprintf(old_path, sizeof(old_path), "%s.1", g_log_path);

    close(g_log_fd);
    g_log_fd = -1;

    if (n > 0 && (size_t)n < sizeof(old_path))
    {
        if (rename(g_log_path, old_path) < 0 && errno != ENOENT)
            perror("rename access log");
    }

    if (log_open() < 0)
        perror("reopen access log");

    g_log_bytes = 0;
}

static int log_write_all(const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len)
    {
        ssize_t n = write(g_log_fd, buf + off, len - off);
        if (n > 0)
        {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
    return 0;
}

void log_access(const char *client_ip, const char *method,
                const char *target, int status, size_t size)
{
    if (g_log_fd < 0)
        return;

    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);

    char time_buf[64];
    time_buf[0] = '\0';
    strftime(time_buf, sizeof(time_buf), "%d/%b/%Y:%H:%M:%S %z", &tm_info);

    char line[4096];
    int n = snprintf(line, sizeof(line),
                     "%s - - [%s] \"%s %s HTTP/1.1\" %d %zu\n",
                     client_ip, time_buf, method, target, status, size);
    if (n < 0)
        return;

    size_t len = (size_t)n;
    if (len >= sizeof(line))
        len = sizeof(line) - 1;

    if (log_write_all(line, len) < 0)
    {
        perror("write access log");
        close(g_log_fd);
        g_log_fd = -1;
        return;
    }

    g_log_bytes += len;
    if (g_log_max > 0 && g_log_bytes >= g_log_max)
        log_rotate();
}

void log_close(void)
{
    if (g_log_fd >= 0)
    {
        close(g_log_fd);
        g_log_fd = -1;
    }
}
