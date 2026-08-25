#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/stat.h>
#include <sys/sendfile.h>
#include <time.h>
#include <errno.h>

#include "http.h"
#include "utils.h"

void send_http_response(int client_fd, const char *status, const char *content_type, const char *body, size_t body_len)
{
    char header[512];
    snprintf(header, sizeof(header),
             "HTTP/1.1 %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n"
             "\r\n",
             status, content_type, body_len);
    write(client_fd, header, strlen(header));
    write(client_fd, body, body_len);
}

void sendfile_response(int client_fd, const char *status, const char *content_type, const char *filename, size_t file_len)
{
    char header[512];
    snprintf(header, sizeof(header),
             "HTTP/1.1 %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n"
             "\r\n",
             status, content_type, file_len);
    write(client_fd, header, strlen(header));

    int fd = open(filename, O_RDONLY);
    if (fd < 0)
    {
        return;
    }

    off_t offset = 0;
    size_t remaining = file_len;
    while (remaining > 0)
    {
        ssize_t sent = sendfile(client_fd, fd, &offset, remaining);
        if (sent <= 0)
        {
            break;
        }
        remaining -= sent;
    }

    close(fd);
}

int read_file_to_body(const char *filename, char **out_body, size_t *out_len)
{
    int fd = open(filename, O_RDONLY);
    if (fd < 0)
    {
        return -1;
    }

    off_t size = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);

    char *body = malloc(size + 1);
    if (!body)
    {
        close(fd);
        return -1;
    }

    ssize_t n = read(fd, body, size);
    close(fd);

    if (n < 0)
    {
        free(body);
        return -1;
    }

    body[n] = '\0';
    *out_body = body;
    *out_len = n;
    return 0;
}

const char *get_content_type(const char *filename)
{
    const char *ext = strrchr(filename, '.');
    if (ext == NULL)
        return "text/plain";

    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".htm") == 0)
        return "text/html";
    if (strcmp(ext, ".css") == 0)
        return "text/css";
    if (strcmp(ext, ".js") == 0)
        return "application/javascript";
    if (strcmp(ext, ".png") == 0)
        return "image/png";
    if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0)
        return "image/jpeg";
    if (strcmp(ext, ".gif") == 0)
        return "image/gif";
    if (strcmp(ext, ".txt") == 0)
        return "text/plain";
    if (strcmp(ext, ".ico") == 0)
        return "image/x-icon";
    if (strcmp(ext, ".svg") == 0)
        return "image/svg+xml";
    if (strcmp(ext, ".webp") == 0)
        return "image/webp";
    return "application/octet-stream";
}