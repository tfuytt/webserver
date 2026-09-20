# webserver

基于 Linux Epoll 的 C 语言静态 Web 服务器，支持高并发和零拷贝文件传输。

## 功能
- HTTP/1.1 GET 请求解析
- 静态文件服务（HTML/CSS/JS/图片）
- 自动识别 Content-Type
- 防目录穿越（过滤 `..`）
- 访问日志（access.log）
- 404/403 错误处理

## 编译运行
make
./webserver

访问 http://127.0.0.1:8080

## 压测结果
ab -n 10000 -c 100 -k http://127.0.0.1:8080/
- QPS: 16718
- 平均响应: 5.98ms

## 项目结构
.
├── include/          # 头文件
├── src/              # 源文件
│   ├── main.c
│   ├── server.c
│   ├── http.c
│   └── utils.c
├── Makefile
├── README.md
└── index.html

## 技术要点
- Epoll 边缘触发 + 非阻塞 I/O
- `sendfile` 零拷贝传输
- 手写 HTTP 请求解析