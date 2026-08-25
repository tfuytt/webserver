#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <string.h>
#include "../include/utils.h"

void set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

void log_access(const char *method, const char *path, int status, size_t size)
{
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char time_buf[32];
    strftime(time_buf, sizeof(time_buf), "%d/%b/%Y:%H:%M:%S %z", tm_info);
    FILE *log = fopen("access.log", "a");
    if (log)
    {
        fprintf(log, "127.0.0.1 - - [%s] \"%s %s HTTP/1.1\" %d %zu\n",
                time_buf, method, path, status, size);
        fclose(log);
    }
}