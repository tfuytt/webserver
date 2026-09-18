#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <ctype.h>
#include <time.h>
#include <limits.h>
#include <strings.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/sendfile.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include "conn.h"
#include "http.h"
#include "db.h"
#include "utils.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define REQ_BUF_SIZE 8192
#define REQ_LINE_MAX 2048
#define HEADER_BUF_SIZE 1024
#define MAX_KEEPALIVE_REQUESTS 100
#define NAME_MAX_LEN 255

static const char DB_ERROR_JSON[] = "{\"error\":\"database unavailable\"}";

typedef enum
{
    CONN_READING,
    CONN_WRITING
} conn_state_t;

typedef enum
{
    METHOD_GET,
    METHOD_HEAD,
    METHOD_OTHER
} http_method_t;

typedef struct
{
    int present;
    unsigned long long start;
    unsigned long long end;
} range_t;

typedef struct
{
    http_method_t method;
    char method_name[16];
    char target[PATH_MAX];     /* 已去掉 query，未解码 */
    char log_target[PATH_MAX]; /* 原始 target，用于日志 */
    int head_only;
    int keep_alive;
    size_t consumed;
    int has_range;
    char range_value[128];
} http_request_t;

struct conn
{
    int fd;
    int epfd;
    conn_state_t state;

    char client_ip[INET_ADDRSTRLEN];
    char rbuf[REQ_BUF_SIZE];
    size_t rlen;

    char *out;
    size_t out_len;
    size_t out_sent;

    int file_fd;
    off_t file_offset;
    size_t file_remaining;

    int requests;
    int keep_alive;
    int head_only;
    size_t req_consumed;
    time_t last_active;

    struct conn *next;
};

static char g_docroot[PATH_MAX];
static int g_docroot_fd = -1;
static conn_t *g_conns;
static int g_conn_count;

/* ---------- 生命周期 ---------- */

int conn_init(const char *docroot)
{
    size_t len = strlen(docroot);
    if (len >= sizeof(g_docroot))
        return -1;

    memcpy(g_docroot, docroot, len + 1);
    g_docroot_fd = open(docroot, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (g_docroot_fd < 0)
    {
        perror("open docroot");
        return -1;
    }
    return 0;
}

void conn_cleanup(void)
{
    if (g_docroot_fd >= 0)
    {
        close(g_docroot_fd);
        g_docroot_fd = -1;
    }
}

conn_t *conn_create(int epfd, int fd, const char *client_ip)
{
    conn_t *c = calloc(1, sizeof(*c));
    if (c == NULL)
        return NULL;

    c->fd = fd;
    c->epfd = epfd;
    c->state = CONN_READING;
    c->file_fd = -1;
    c->last_active = time(NULL);

    /* 响应头与 sendfile 分两次写；禁用 Nagle，避免 keep-alive 下 40ms 延迟 */
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    if (client_ip != NULL && client_ip[0] != '\0')
    {
        size_t len = strlen(client_ip);
        if (len >= sizeof(c->client_ip))
            len = sizeof(c->client_ip) - 1;
        memcpy(c->client_ip, client_ip, len);
        c->client_ip[len] = '\0';
    }
    else
    {
        memcpy(c->client_ip, "unknown", 8);
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
    ev.data.ptr = c;

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0)
    {
        perror("epoll_ctl: client");
        free(c);
        return NULL;
    }

    c->next = g_conns;
    g_conns = c;
    g_conn_count++;
    return c;
}

void conn_destroy(conn_t *c)
{
    if (c == NULL)
        return;

    if (c->epfd >= 0)
        epoll_ctl(c->epfd, EPOLL_CTL_DEL, c->fd, NULL);

    if (c->file_fd >= 0)
        close(c->file_fd);
    free(c->out);
    close(c->fd);

    conn_t **pp = &g_conns;
    while (*pp != NULL)
    {
        if (*pp == c)
        {
            *pp = c->next;
            break;
        }
        pp = &(*pp)->next;
    }

    g_conn_count--;
    free(c);
}

void conn_destroy_all(void)
{
    while (g_conns != NULL)
        conn_destroy(g_conns);
}

int conn_count(void)
{
    return g_conn_count;
}

void conn_sweep(time_t now, int idle_timeout)
{
    conn_t *c = g_conns;
    while (c != NULL)
    {
        conn_t *next = c->next;
        if (now - c->last_active >= idle_timeout)
            conn_destroy(c);
        c = next;
    }
}

static void conn_arm(conn_t *c, uint32_t events)
{
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.ptr = c;

    if (epoll_ctl(c->epfd, EPOLL_CTL_MOD, c->fd, &ev) < 0)
        perror("epoll_ctl: mod");
}

static void conn_arm_read(conn_t *c)
{
    conn_arm(c, EPOLLIN | EPOLLET | EPOLLRDHUP);
}

static void conn_arm_write(conn_t *c)
{
    conn_arm(c, EPOLLOUT | EPOLLET | EPOLLRDHUP);
}

/* ---------- 路径处理 ---------- */

static int hex_value(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int url_decode(const char *src, char *dst, size_t cap, int *status)
{
    size_t out = 0;

    for (size_t i = 0; src[i] != '\0'; i++)
    {
        unsigned char ch = (unsigned char)src[i];

        if (ch == '%')
        {
            int hi = hex_value((unsigned char)src[i + 1]);
            int lo = hi < 0 ? -1 : hex_value((unsigned char)src[i + 2]);
            if (hi < 0 || lo < 0)
            {
                *status = 400;
                return -1;
            }
            ch = (unsigned char)((hi << 4) | lo);
            if (ch == '\0' || ch < 0x20 || ch == 0x7f)
            {
                *status = 400;
                return -1;
            }
            i += 2;
        }

        if (out + 1 >= cap)
        {
            *status = 414;
            return -1;
        }
        dst[out++] = (char)ch;
    }

    dst[out] = '\0';
    return 0;
}

/*
 * 从 docroot fd 出发逐组件 openat：
 * - 任何 ".." 组件返回 403
 * - 任何软链（O_NOFOLLOW）返回 403
 * - 中间组件必须是目录，最终组件必须是普通文件
 */
static int open_request_path(const char *path, struct stat *st, int *status)
{
    const char *p = path;
    while (*p == '/')
        p++;
    if (*p == '\0')
        p = "index.html";

    int dirfd = dup(g_docroot_fd);
    if (dirfd < 0)
    {
        *status = 500;
        return -1;
    }

    while (*p != '\0')
    {
        while (*p == '/')
            p++;
        if (*p == '\0')
            break;

        const char *start = p;
        while (*p != '\0' && *p != '/')
            p++;
        size_t len = (size_t)(p - start);

        if (len == 1 && start[0] == '.')
            continue;

        if (len == 2 && start[0] == '.' && start[1] == '.')
        {
            close(dirfd);
            *status = 403;
            return -1;
        }

        if (len > NAME_MAX_LEN)
        {
            close(dirfd);
            *status = 414;
            return -1;
        }

        char name[NAME_MAX_LEN + 1];
        memcpy(name, start, len);
        name[len] = '\0';

        int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        if (*p == '/')
            flags |= O_DIRECTORY;

        int next = openat(dirfd, name, flags);
        if (next < 0)
        {
            int err = errno;
            close(dirfd);
            if (err == EACCES || err == ELOOP)
                *status = 403;
            else if (err == ENAMETOOLONG)
                *status = 414;
            else
                *status = 404;
            return -1;
        }

        close(dirfd);
        dirfd = next;
    }

    if (fstat(dirfd, st) < 0)
    {
        close(dirfd);
        *status = 500;
        return -1;
    }

    if (!S_ISREG(st->st_mode))
    {
        close(dirfd);
        *status = 404;
        return -1;
    }

    return dirfd;
}

/* ---------- 请求解析 ---------- */

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;

    char *end = s + strlen(s);
    while (end > s &&
           (end[-1] == ' ' || end[-1] == '\t' ||
            end[-1] == '\r' || end[-1] == '\n'))
        *--end = '\0';

    return s;
}

static int parse_headers(conn_t *c, size_t line_len, size_t header_end,
                         http_request_t *req, int *conn_close,
                         int *conn_keep, int *status)
{
    *conn_close = 0;
    *conn_keep = 0;

    size_t start = line_len + 2;
    if (start >= header_end)
        return 0;

    c->rbuf[header_end] = '\0';
    char *headers = c->rbuf + start;
    char *save = NULL;

    int cl_seen = 0;
    unsigned long long cl = 0;

    for (char *line = strtok_r(headers, "\r\n", &save);
         line != NULL;
         line = strtok_r(NULL, "\r\n", &save))
    {
        char *colon = strchr(line, ':');
        if (colon == NULL)
        {
            *status = 400;
            return -1;
        }

        *colon = '\0';
        char *name = trim(line);
        char *value = trim(colon + 1);

        if (name[0] == '\0')
        {
            *status = 400;
            return -1;
        }

        if (strcasecmp(name, "connection") == 0)
        {
            char *sv = NULL;
            for (char *tok = strtok_r(value, ",", &sv);
                 tok != NULL;
                 tok = strtok_r(NULL, ",", &sv))
            {
                tok = trim(tok);
                if (strcasecmp(tok, "close") == 0)
                    *conn_close = 1;
                else if (strcasecmp(tok, "keep-alive") == 0)
                    *conn_keep = 1;
            }
        }
        else if (strcasecmp(name, "content-length") == 0)
        {
            if (value[0] == '\0' || !isdigit((unsigned char)value[0]))
            {
                *status = 400;
                return -1;
            }

            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(value, &end, 10);
            if (errno != 0 || end == value || *end != '\0')
            {
                *status = 400;
                return -1;
            }

            if (cl_seen && cl != v)
            {
                *status = 400;
                return -1;
            }
            cl_seen = 1;
            cl = v;
        }
        else if (strcasecmp(name, "transfer-encoding") == 0)
        {
            *status = 400;
            return -1;
        }
        else if (strcasecmp(name, "range") == 0)
        {
            if (strlen(value) >= sizeof(req->range_value))
            {
                *status = 416;
                return -1;
            }
            memcpy(req->range_value, value, strlen(value) + 1);
            req->has_range = 1;
        }
    }

    if (cl_seen && cl > 0)
    {
        *status = 400;
        return -1;
    }

    return 0;
}

static int parse_request(conn_t *c, size_t header_end, http_request_t *req)
{
    memset(req, 0, sizeof(*req));
    req->method = METHOD_OTHER;

    size_t line_len = 0;
    while (line_len + 1 < c->rlen &&
           !(c->rbuf[line_len] == '\r' && c->rbuf[line_len + 1] == '\n'))
        line_len++;

    if (line_len + 1 >= c->rlen)
        return 400;
    if (line_len >= REQ_LINE_MAX)
        return 414;

    char line[REQ_LINE_MAX];
    memcpy(line, c->rbuf, line_len);
    line[line_len] = '\0';

    char *save = NULL;
    char *method = strtok_r(line, " \t", &save);
    char *target = strtok_r(NULL, " \t", &save);
    char *version = strtok_r(NULL, " \t", &save);

    if (method == NULL || target == NULL || version == NULL)
        return 400;
    if (strtok_r(NULL, " \t", &save) != NULL)
        return 400;

    size_t mlen = strlen(method);
    if (mlen == 0 || mlen >= sizeof(req->method_name))
        return 400;
    memcpy(req->method_name, method, mlen + 1);

    if (strcasecmp(method, "GET") == 0)
        req->method = METHOD_GET;
    else if (strcasecmp(method, "HEAD") == 0)
    {
        req->method = METHOD_HEAD;
        req->head_only = 1;
    }

    int http11;
    if (strcasecmp(version, "HTTP/1.1") == 0)
        http11 = 1;
    else if (strcasecmp(version, "HTTP/1.0") == 0)
        http11 = 0;
    else
        return 505;

    if (target[0] != '/')
        return 400;

    size_t tlen = strlen(target);
    if (tlen >= sizeof(req->target))
        return 414;
    memcpy(req->target, target, tlen + 1);
    memcpy(req->log_target, target, tlen + 1);

    char *query = strpbrk(req->target, "?#");
    if (query != NULL)
        *query = '\0';

    if (req->method == METHOD_OTHER)
        return 405;

    int conn_close = 0;
    int conn_keep = 0;
    int status = 400;
    if (parse_headers(c, line_len, header_end, req,
                      &conn_close, &conn_keep, &status) < 0)
        return status;

    int keep = http11 ? 1 : 0;
    if (conn_close)
        keep = 0;
    else if (conn_keep)
        keep = 1;

    req->keep_alive = keep;
    req->consumed = header_end + 4;
    return 0;
}

/* ---------- Range ---------- */

static int parse_span(const char *s, const char *end, unsigned long long *out)
{
    size_t len = (size_t)(end - s);
    if (len == 0 || len >= 32)
        return -1;

    char tmp[32];
    for (size_t i = 0; i < len; i++)
    {
        if (!isdigit((unsigned char)s[i]))
            return -1;
        tmp[i] = s[i];
    }
    tmp[len] = '\0';

    char *e = NULL;
    errno = 0;
    unsigned long long v = strtoull(tmp, &e, 10);
    if (errno != 0 || e == tmp || *e != '\0')
        return -1;

    *out = v;
    return 0;
}

static int parse_range(const char *value, unsigned long long size, range_t *r)
{
    if (strncmp(value, "bytes=", 6) != 0)
        return -1;

    const char *spec = value + 6;
    if (strchr(spec, ',') != NULL)
        return -1;

    const char *dash = strchr(spec, '-');
    if (dash == NULL || size == 0)
        return -1;

    const char *value_end = value + strlen(value);
    unsigned long long start;
    unsigned long long end;

    if (dash == spec)
    {
        unsigned long long suffix;
        if (parse_span(dash + 1, value_end, &suffix) < 0 || suffix == 0)
            return -1;
        start = suffix >= size ? 0 : size - suffix;
        end = size - 1;
    }
    else
    {
        if (parse_span(spec, dash, &start) < 0 || start >= size)
            return -1;

        if (dash[1] == '\0')
        {
            end = size - 1;
        }
        else
        {
            if (parse_span(dash + 1, value_end, &end) < 0 || end < start)
                return -1;
            if (end >= size)
                end = size - 1;
        }
    }

    r->present = 1;
    r->start = start;
    r->end = end;
    return 0;
}

/* ---------- 响应构造 ---------- */

static int start_body(conn_t *c, int status, const char *content_type,
                      const char *body, size_t body_len,
                      const char *extra_headers)
{
    char header[HEADER_BUF_SIZE];
    int header_len = http_format_header(header, sizeof(header), status,
                                        content_type, body_len,
                                        c->keep_alive, extra_headers);
    if (header_len < 0)
        return -1;

    size_t send_len = c->head_only ? 0 : body_len;
    char *out = malloc((size_t)header_len + send_len);
    if (out == NULL)
        return -1;

    memcpy(out, header, (size_t)header_len);
    if (send_len > 0)
        memcpy(out + header_len, body, send_len);

    free(c->out);
    c->out = out;
    c->out_len = (size_t)header_len + send_len;
    c->out_sent = 0;
    c->state = CONN_WRITING;
    c->last_active = time(NULL);
    return 0;
}

static int start_error(conn_t *c, int status)
{
    char body[256];
    int body_len = snprintf(body, sizeof(body), "<h1>%d %s</h1>\n",
                            status, http_status_text(status));
    if (body_len < 0 || (size_t)body_len >= sizeof(body))
        return -1;

    const char *extra = (status == 405) ? "Allow: GET, HEAD\r\n" : NULL;
    return start_body(c, status, "text/html; charset=utf-8",
                      body, (size_t)body_len, extra);
}

static int start_416(conn_t *c, unsigned long long total)
{
    char body[128];
    int body_len = snprintf(body, sizeof(body),
                            "<h1>416 Range Not Satisfiable</h1>\n");
    if (body_len < 0 || (size_t)body_len >= sizeof(body))
        return -1;

    char extra[128];
    int n = snprintf(extra, sizeof(extra),
                     "Content-Range: bytes */%llu\r\n", total);
    if (n < 0 || (size_t)n >= sizeof(extra))
        return -1;

    return start_body(c, 416, "text/html; charset=utf-8",
                      body, (size_t)body_len, extra);
}

static int start_json(conn_t *c, int status, const char *json, size_t len)
{
    return start_body(c, status, "application/json; charset=utf-8",
                      json, len, NULL);
}

static int start_file(conn_t *c, const char *path, const struct stat *st,
                      int fd, const range_t *range)
{
    unsigned long long total = (unsigned long long)st->st_size;
    unsigned long long start = 0;
    unsigned long long end = total > 0 ? total - 1 : 0;
    size_t content_len;
    int status;

    char extra[256];
    int n;

    if (range->present)
    {
        status = 206;
        start = range->start;
        end = range->end;
        content_len = (size_t)(end - start + 1);
        n = snprintf(extra, sizeof(extra),
                     "Content-Range: bytes %llu-%llu/%llu\r\n"
                     "Accept-Ranges: bytes\r\n",
                     start, end, total);
    }
    else
    {
        status = 200;
        content_len = (size_t)total;
        n = snprintf(extra, sizeof(extra), "Accept-Ranges: bytes\r\n");
    }

    if (n < 0 || (size_t)n >= sizeof(extra))
    {
        close(fd);
        return -1;
    }

    char header[HEADER_BUF_SIZE];
    int header_len = http_format_header(header, sizeof(header), status,
                                        get_content_type(path),
                                        content_len, c->keep_alive, extra);
    if (header_len < 0)
    {
        close(fd);
        return -1;
    }

    char *out = malloc((size_t)header_len);
    if (out == NULL)
    {
        close(fd);
        return -1;
    }
    memcpy(out, header, (size_t)header_len);

    free(c->out);
    c->out = out;
    c->out_len = (size_t)header_len;
    c->out_sent = 0;
    c->file_fd = fd;
    c->file_offset = (off_t)start;
    c->file_remaining = c->head_only ? 0 : content_len;
    c->state = CONN_WRITING;
    c->last_active = time(NULL);
    return 0;
}

/* ---------- 请求分发 ---------- */

/* 目录请求（"/"、"//"）实际映射到 index.html，MIME 也应按它判断 */
static const char *mime_name(const char *path)
{
    size_t slash_only = strspn(path, "/");
    if (path[slash_only] == '\0')
        return "index.html";

    const char *slash = strrchr(path, '/');
    if (slash != NULL && slash[1] != '\0')
        return slash + 1;
    return path;
}

static int handle_request(conn_t *c, size_t header_end)
{
    http_request_t req;
    int status = parse_request(c, header_end, &req);

    c->head_only = req.head_only;

    if (status != 0)
    {
        c->keep_alive = 0;
        c->req_consumed = 0;
        log_access(c->client_ip,
                   req.method_name[0] ? req.method_name : "-",
                   req.log_target[0] ? req.log_target : "-",
                   status, 0);
        return start_error(c, status) == 0 ? 1 : -1;
    }

    c->keep_alive = req.keep_alive &&
                    (c->requests + 1 < MAX_KEEPALIVE_REQUESTS);
    c->req_consumed = req.consumed;

    if (strcmp(req.target, "/users") == 0)
    {
        char *json = db_get_users_json();
        if (json == NULL)
        {
            log_access(c->client_ip, req.method_name, req.log_target, 503, 0);
            return start_json(c, 503, DB_ERROR_JSON,
                              sizeof(DB_ERROR_JSON) - 1) == 0
                       ? 1
                       : -1;
        }

        size_t json_len = strlen(json);
        int rc = start_json(c, 200, json, json_len);
        free(json);
        log_access(c->client_ip, req.method_name, req.log_target,
                   200, json_len);
        return rc == 0 ? 1 : -1;
    }

    char decoded[PATH_MAX];
    if (url_decode(req.target, decoded, sizeof(decoded), &status) < 0)
    {
        c->keep_alive = 0;
        log_access(c->client_ip, req.method_name, req.log_target, status, 0);
        return start_error(c, status) == 0 ? 1 : -1;
    }

    struct stat st;
    int fd = open_request_path(decoded, &st, &status);
    if (fd < 0)
    {
        log_access(c->client_ip, req.method_name, req.log_target, status, 0);
        return start_error(c, status) == 0 ? 1 : -1;
    }

    range_t range;
    memset(&range, 0, sizeof(range));
    if (req.has_range &&
        parse_range(req.range_value, (unsigned long long)st.st_size, &range) < 0)
    {
        close(fd);
        log_access(c->client_ip, req.method_name, req.log_target, 416, 0);
        return start_416(c, (unsigned long long)st.st_size) == 0 ? 1 : -1;
    }

    size_t content_len = range.present
                             ? (size_t)(range.end - range.start + 1)
                             : (size_t)st.st_size;
    int resp_status = range.present ? 206 : 200;
    log_access(c->client_ip, req.method_name, req.log_target,
               resp_status, content_len);

    return start_file(c, mime_name(decoded), &st, fd, &range) == 0 ? 1 : -1;
}

/* ---------- 读写状态机 ---------- */

static int finish_response(conn_t *c)
{
    if (c->file_fd >= 0)
    {
        close(c->file_fd);
        c->file_fd = -1;
    }

    free(c->out);
    c->out = NULL;
    c->out_len = 0;
    c->out_sent = 0;

    if (c->keep_alive && c->requests < MAX_KEEPALIVE_REQUESTS)
    {
        if (c->req_consumed > c->rlen)
            return -1;

        memmove(c->rbuf, c->rbuf + c->req_consumed,
                c->rlen - c->req_consumed);
        c->rlen -= c->req_consumed;
        c->req_consumed = 0;
        c->requests++;
        c->state = CONN_READING;
        c->keep_alive = 0;
        c->head_only = 0;
        conn_arm_read(c);
        return 2;
    }

    return 1;
}

static int conn_read(conn_t *c)
{
    for (;;)
    {
        char *end = memmem(c->rbuf, c->rlen, "\r\n\r\n", 4);
        if (end != NULL)
            return handle_request(c, (size_t)(end - c->rbuf));

        if (c->rlen == sizeof(c->rbuf))
        {
            c->keep_alive = 0;
            c->head_only = 0;
            log_access(c->client_ip, "-", "-", 431, 0);
            return start_error(c, 431) == 0 ? 1 : -1;
        }

        ssize_t n = recv(c->fd, c->rbuf + c->rlen,
                         sizeof(c->rbuf) - c->rlen, 0);
        if (n == 0)
            return -1;
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return 0;
            return -1;
        }

        c->rlen += (size_t)n;
        c->last_active = time(NULL);
    }
}

static int conn_write(conn_t *c)
{
    while (c->out_sent < c->out_len)
    {
        ssize_t n = send(c->fd, c->out + c->out_sent,
                         c->out_len - c->out_sent, MSG_NOSIGNAL);
        if (n > 0)
        {
            c->out_sent += (size_t)n;
            c->last_active = time(NULL);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            conn_arm_write(c);
            return 0;
        }
        return -1;
    }

    free(c->out);
    c->out = NULL;
    c->out_len = 0;
    c->out_sent = 0;

    while (c->file_remaining > 0)
    {
        if (c->file_fd < 0)
            return -1;

        off_t offset = c->file_offset;
        ssize_t n = sendfile(c->fd, c->file_fd, &offset, c->file_remaining);
        if (n > 0)
        {
            c->file_offset = offset;
            c->file_remaining -= (size_t)n;
            c->last_active = time(NULL);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            conn_arm_write(c);
            return 0;
        }
        return -1;
    }

    return finish_response(c);
}

int conn_drive(conn_t *c)
{
    for (;;)
    {
        if (c->state == CONN_READING)
        {
            int r = conn_read(c);
            if (r < 0)
                return -1;
            if (r == 0)
                return 0;
        }

        if (c->state == CONN_WRITING)
        {
            int w = conn_write(c);
            if (w < 0)
                return -1;
            if (w == 0)
                return 0;
            if (w == 1)
                return 1;
            /* w == 2：keep-alive，继续处理缓冲区中的下一个请求 */
        }
    }
}
