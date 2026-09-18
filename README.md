# webserver

基于 Linux Epoll + 非阻塞 I/O 的 C 语言静态 Web 服务器，支持 keep-alive、HEAD、
单区间 Range、异步 MySQL `/users` 与按大小轮转的访问日志。

## 功能

- HTTP/1.1 keep-alive、pipelining，每连接最多 100 个请求
- GET / HEAD 静态文件服务（HTML/CSS/JS/图片）
- 自动识别 Content-Type
- 单区间 `Range` 请求（206/416、`Accept-Ranges`、`Content-Range`）
- URL 百分号解码
- 防目录穿越：`openat` 逐组件打开，拒绝 `..` 与软链（`O_NOFOLLOW`）
- 非阻塞连接状态机：正确处理 `EAGAIN`、部分写、慢客户端和流水线请求
- 请求大小限制、空闲连接超时、最大连接数限制
- 访问日志：真实客户端 IP、常开 fd、按大小轮转
- JSON 完整转义
- 可选 MySQL `/users` 接口：后台线程刷新缓存，不阻塞事件循环
- 400/403/404/405/414/416/431/500/503/505 错误处理

## 编译运行

```bash
make
./webserver
```

访问 http://127.0.0.1:8080

### 环境变量

| 变量 | 默认值 | 说明 |
|---|---|---|
| `PORT` | `8080` | 监听端口 |
| `WEBSERVER_ROOT` | 当前目录 | 静态文件根目录，启动时解析为绝对路径 |
| `CONN_IDLE_TIMEOUT` | `30` | 空闲/keep-alive 连接超时（秒），1–3600 |
| `LOG_PATH` | `access.log` | 访问日志路径 |
| `LOG_MAX_BYTES` | `10485760` | 日志轮转阈值；`0` 表示不轮转 |
| `DB_HOST` | `localhost` | MySQL 主机 |
| `DB_PORT` | `3306` | MySQL 端口 |
| `DB_USER` | `dev` | MySQL 用户 |
| `DB_PASSWORD` | 空 | MySQL 密码，需要显式设置 |
| `DB_NAME` | `testdb` | 数据库名 |
| `DB_REFRESH_INTERVAL` | `5` | `/users` 缓存刷新间隔（秒） |

示例：

```bash
PORT=18080 WEBSERVER_ROOT=/var/www \
DB_USER=dev DB_PASSWORD='your-password' DB_NAME=testdb \
./webserver
```

MySQL 是可选的：后台线程连接失败不会阻止静态服务启动，`/users` 返回 503；
连接成功后每 `DB_REFRESH_INTERVAL` 秒刷新一次缓存，断线期间同样返回 503。

## 测试

```bash
make test
```

测试会启动真实二进制，覆盖：

- P0：路径穿越、软链、RST、超大请求、分片请求、8 MB 慢速下载、空闲超时、并发、fd 泄漏
- P1：keep-alive、流水线、HEAD、Range、URL 解码、日志轮转、真实 IP、异步 DB 启动
- JSON 单元测试：转义、动态缓冲、上限

## 压测结果

2026-10-23 在本机 WSL 复测（MySQL 停止，keep-alive 开启）：

```
ab -k -n 10000 -c 100 http://127.0.0.1:18093/
- QPS: 59805
- Failed requests: 0
- Keep-Alive requests: 9947
- 平均响应: 1.672ms
```

P1 之前（每请求一条连接）为 QPS 43382。keep-alive 场景下响应头与 `sendfile`
分两次写，因此连接启用了 `TCP_NODELAY`，避免 Nagle + delayed ACK 造成约 40ms 延迟。

## 项目结构

```
.
├── include/          # 头文件
│   ├── conn.h        # 连接状态机、请求解析、路径处理
│   ├── db.h          # 异步 MySQL 缓存
│   ├── http.h        # 响应头、状态文本、MIME
│   ├── json.h        # JSON 转义与动态 buffer
│   ├── server.h
│   └── utils.h       # 非阻塞、访问日志
├── src/
│   ├── main.c        # 启动、信号、accept、epoll 分发
│   ├── server.c      # socket/bind/listen
│   ├── conn.c        # 请求解析、openat 路径、keep-alive、HEAD/Range
│   ├── http.c        # 响应头、状态文本、MIME
│   ├── utils.c       # 非阻塞、日志 fd/轮转
│   ├── db.c          # MySQL 后台刷新线程
│   └── json.c        # JSON 转义/builder
├── tests/
│   ├── http_client.py
│   ├── p0_test.py
│   ├── p1_test.py
│   └── json_test.c
├── Makefile
├── README.md
└── index.html
```

## 技术要点

- Epoll：监听 fd 使用水平触发，客户端 fd 读写都循环到 `EAGAIN`
- `sendfile` 零拷贝 + `out_sent`/`file_offset`/`file_remaining` 状态，`EAGAIN` 后等 `EPOLLOUT` 续传
- keep-alive：响应完成后 `memmove` 掉已消费字节，继续解析缓冲区中的流水线请求
- HEAD：发送完整响应头，但不发送 body
- Range：只支持单区间；多区间/非法区间返回 416
- 路径安全：解码后从 docroot fd 逐组件 `openat`，`..` 和软链均返回 403
- 日志：单 fd `O_APPEND` + `write`，超过阈值 `rename` 为 `access.log.1`
- DB：独立 pthread 连接/查询/刷新，事件循环只读缓存副本
- `SIGPIPE` 被忽略，客户端 RST 不会终止服务
- 连接启用 `TCP_NODELAY`，避免 keep-alive 下的小包延迟

## 当前限制

- 只支持 GET/HEAD；请求体（`Content-Length > 0` 或 `Transfer-Encoding`）返回 400 并关闭
- 只支持单区间 Range，不支持 multipart/byteranges
- 暂不支持 TLS、鉴权、HTTP/2、gzip、目录列表、ETag/If-Modified-Since
- `/users` 缓存最多有 `DB_REFRESH_INTERVAL` 秒延迟；数据库断线时返回 503
- `..` 与 docroot 内软链一律拒绝，不做路径归一化
- 日志按大小轮转，不压缩旧日志；事件循环仍为单线程
