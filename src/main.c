#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "server.h"
#include "conn.h"
#include "http.h"
#include "db.h"
#include "utils.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MAX_EVENTS 64
#define MAX_CONNS 1024
#define DEFAULT_PORT 8080
#define DEFAULT_IDLE_TIMEOUT 30
#define DEFAULT_LOG_MAX_BYTES (10UL * 1024 * 1024)

static volatile sig_atomic_t g_stop;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int parse_int_env(const char *value, int min, int max, int *out)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || v < min || v > max)
        return -1;
    *out = (int)v;
    return 0;
}

static int parse_size_env(const char *value, size_t *out)
{
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' ||
        v > (unsigned long long)SIZE_MAX)
        return -1;
    *out = (size_t)v;
    return 0;
}

static void accept_all(int listen_fd, int epoll_fd)
{
    for (;;)
    {
        struct sockaddr_storage addr;
        socklen_t addrlen = sizeof(addr);
        int fd = accept4(listen_fd, (struct sockaddr *)&addr, &addrlen,
                         SOCK_NONBLOCK | SOCK_CLOEXEC);

        if (fd < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            if (errno == EMFILE || errno == ENFILE)
            {
                perror("accept");
                usleep(50000);
                break;
            }
            perror("accept");
            break;
        }

        char client_ip[INET_ADDRSTRLEN] = "unknown";
        if (addr.ss_family == AF_INET)
        {
            struct sockaddr_in *in = (struct sockaddr_in *)&addr;
            if (inet_ntop(AF_INET, &in->sin_addr,
                          client_ip, sizeof(client_ip)) == NULL)
                memcpy(client_ip, "unknown", 8);
        }

        if (conn_count() >= MAX_CONNS)
        {
            static const char body[] = "<h1>503 Service Unavailable</h1>\n";
            char header[512];
            int header_len = http_format_header(header, sizeof(header), 503,
                                                "text/html; charset=utf-8",
                                                sizeof(body) - 1, 0, NULL);
            if (header_len > 0)
            {
                send(fd, header, (size_t)header_len, MSG_NOSIGNAL);
                send(fd, body, sizeof(body) - 1, MSG_NOSIGNAL);
            }
            close(fd);
            continue;
        }

        if (conn_create(epoll_fd, fd, client_ip) == NULL)
            close(fd);
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0)
    {
        perror("sigaction");
        return 1;
    }

    int port = DEFAULT_PORT;
    const char *port_env = getenv("PORT");
    if (port_env != NULL && parse_int_env(port_env, 1, 65535, &port) < 0)
    {
        fprintf(stderr, "无效 PORT: %s\n", port_env);
        return 1;
    }

    int idle_timeout = DEFAULT_IDLE_TIMEOUT;
    const char *timeout_env = getenv("CONN_IDLE_TIMEOUT");
    if (timeout_env != NULL &&
        parse_int_env(timeout_env, 1, 3600, &idle_timeout) < 0)
    {
        fprintf(stderr, "无效 CONN_IDLE_TIMEOUT: %s\n", timeout_env);
        return 1;
    }

    size_t log_max_bytes = DEFAULT_LOG_MAX_BYTES;
    const char *log_max_env = getenv("LOG_MAX_BYTES");
    if (log_max_env != NULL &&
        parse_size_env(log_max_env, &log_max_bytes) < 0)
    {
        fprintf(stderr, "无效 LOG_MAX_BYTES: %s，使用默认值\n", log_max_env);
        log_max_bytes = DEFAULT_LOG_MAX_BYTES;
    }

    const char *log_path = getenv("LOG_PATH");
    if (log_path == NULL || log_path[0] == '\0')
        log_path = "access.log";

    char docroot[PATH_MAX];
    const char *root_env = getenv("WEBSERVER_ROOT");
    if (realpath(root_env ? root_env : ".", docroot) == NULL)
    {
        fprintf(stderr, "无效 WEBSERVER_ROOT: %s\n", strerror(errno));
        return 1;
    }

    if (conn_init(docroot) < 0)
    {
        fprintf(stderr, "无法打开 docroot: %s\n", docroot);
        return 1;
    }

    if (log_init(log_path, log_max_bytes) < 0)
        fprintf(stderr, "警告: 无法打开访问日志 %s，日志将关闭\n", log_path);

    /* MySQL 在后台连接/刷新，不阻塞静态服务启动 */
    if (db_start() < 0)
        fprintf(stderr, "警告: MySQL 后台刷新未启动，/users 将返回 503\n");

    int listen_fd = create_server(port);
    if (listen_fd < 0)
    {
        fprintf(stderr, "服务器启动失败\n");
        db_stop();
        log_close();
        conn_cleanup();
        return 1;
    }

    int epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd < 0)
    {
        perror("epoll_create1");
        close(listen_fd);
        db_stop();
        log_close();
        conn_cleanup();
        return 1;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN; /* 监听 fd 使用水平触发，EMFILE 时可重试 */
    ev.data.ptr = NULL;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) < 0)
    {
        perror("epoll_ctl: listen_fd");
        close(listen_fd);
        close(epoll_fd);
        db_stop();
        log_close();
        conn_cleanup();
        return 1;
    }

    printf("HTTP 服务器已启动: http://localhost:%d (docroot=%s, log=%s)\n",
           port, docroot, log_path);

    struct epoll_event events[MAX_EVENTS];
    time_t last_sweep = time(NULL);
    while (!g_stop)
    {
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 1000);
        if (nfds < 0)
        {
            if (errno == EINTR)
                continue;
            perror("epoll_wait");
            break;
        }

        for (int i = 0; i < nfds; i++)
        {
            conn_t *c = events[i].data.ptr;
            uint32_t evs = events[i].events;

            if (c == NULL)
            {
                accept_all(listen_fd, epoll_fd);
                continue;
            }

            if (evs & (EPOLLERR | EPOLLHUP))
            {
                conn_destroy(c);
                continue;
            }

            int r = conn_drive(c);
            if (r != 0)
                conn_destroy(c);
        }

        time_t now = time(NULL);
        if (now - last_sweep >= 1)
        {
            conn_sweep(now, idle_timeout);
            last_sweep = now;
        }
    }

    conn_destroy_all();
    db_stop();
    log_close();
    conn_cleanup();
    close(listen_fd);
    close(epoll_fd);
    return 0;
}
