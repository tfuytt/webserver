#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "server.h"
#include "http.h"
#include "utils.h"
#include "db.h"

#define MAX_EVENTS 64
#define PORT 8080

int main()
{
    // 初始化MySQL
    if (db_init() != 0)
    {
        fprintf(stderr, "数据库初始化失败\n");
        return 1;
    }

    // 创建监听套接字（封装在 server.c 中）
    int listen_fd = create_server(PORT);
    if (listen_fd < 0)
    {
        fprintf(stderr, "服务器启动失败\n");
        return 1;
    }

    // 创建 epoll 实例
    int epoll_fd = epoll_create1(0);
    if (epoll_fd < 0)
    {
        perror("epoll_create1");
        close(listen_fd);
        return 1;
    }

    // 将 listen_fd 注册到 epoll（边缘触发）
    struct epoll_event ev;
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = listen_fd;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) < 0)
    {
        perror("epoll_ctl: listen_fd");
        close(listen_fd);
        close(epoll_fd);
        return 1;
    }

    printf("HTTP 服务器已启动: http://localhost:%d\n", PORT);

    // 事件循环
    struct epoll_event events[MAX_EVENTS];
    while (1)
    {
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, -1);
        if (nfds < 0)
        {
            perror("epoll_wait");
            break;
        }

        for (int i = 0; i < nfds; i++)
        {
            int fd = events[i].data.fd;

            // 如果是监听套接字，接受新连接
            if (fd == listen_fd)
            {
                while (1)
                {
                    struct sockaddr_in client_addr;
                    socklen_t client_len = sizeof(client_addr);
                    int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_len);
                    if (client_fd < 0)
                    {
                        if (errno == EAGAIN || errno == EWOULDBLOCK)
                        {
                            break; // 已读完所有等待连接
                        }
                        perror("accept");
                        break;
                    }
                    printf("新连接 (fd=%d)\n", client_fd);
                    set_nonblocking(client_fd);
                    ev.events = EPOLLIN | EPOLLET;
                    ev.data.fd = client_fd;
                    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev) < 0)
                    {
                        perror("epoll_ctl: client_fd");
                        close(client_fd);
                    }
                }
            }
            // 如果是客户端套接字，处理 HTTP 请求
            else
            {
                char buffer[1024];
                ssize_t n = read(fd, buffer, sizeof(buffer) - 1);
                if (n <= 0)
                {
                    close(fd);
                    epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
                    printf("fd=%d 关闭\n", fd);
                    continue;
                }
                buffer[n] = '\0';

                // 解析请求行
                char method[16], path[256], version[16];
                sscanf(buffer, "%s %s %s", method, path, version);

                // 新增：/users 接口
                if (strcmp(path, "/users") == 0)
                {
                    char *json = db_get_users_json();
                    send_http_response(fd, "200 OK", "application/json", json, strlen(json));
                    free(json);
                    close(fd);
                    epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
                    continue;
                }

                // 提取文件名（去掉开头的 /）
                char *filename = path;
                if (filename[0] == '/')
                    filename++;

                // 安全检查：防止目录穿越
                if (strstr(filename, ".."))
                {
                    send_http_response(fd, "403 Forbidden", "text/html",
                                       "<h1>403 Forbidden</h1>", 21);
                    close(fd);
                    epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
                    continue;
                }

                // 默认首页
                if (strlen(filename) == 0)
                {
                    filename = "index.html";
                }

                // 尝试打开文件
                struct stat st;
                if (stat(filename, &st) == 0 && S_ISREG(st.st_mode))
                {
                    size_t file_size = st.st_size;
                    log_access(method, path, 200, file_size);
                    sendfile_response(fd, "200 OK", get_content_type(filename),
                                      filename, file_size);
                }
                else
                {
                    log_access(method, path, 404, 0);
                    send_http_response(fd, "404 Not Found", "text/html",
                                       "<h1>404 Not Found</h1>", 21);
                }

                close(fd);
                epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
                printf("响应已发送, fd=%d 关闭\n", fd);
            }
        }
    }

    // 清理（正常情况下不会执行到这里）
    db_close();
    close(listen_fd);
    close(epoll_fd);
    return 0;
}