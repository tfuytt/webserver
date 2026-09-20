# webserver

基于 Linux Epoll 的 C 语言 Web 服务器，支持高并发、零拷贝传输和动态数据库接口。

## 功能
- HTTP/1.1 GET 请求解析
- 静态文件服务（HTML/CSS/JS/图片）
- 自动识别 Content-Type
- 防目录穿越（过滤 `..`）
- 访问日志（access.log）
- 404/403 错误处理
- 动态接口 `/users`：从 MySQL 查询用户列表并返回 JSON
- sendfile 零拷贝传输

## 编译运行
make
./webserver

访问：
- 静态页面：http://localhost:8080/index.html
- 用户列表：http://localhost:8080/users

## 压测结果
ab -n 10000 -c 100 -k http://127.0.0.1:8080/
- QPS: 16718
- 平均响应: 5.98ms

## 项目结构
.
├── include/          # 头文件
│   ├── server.h
│   ├── http.h
│   ├── utils.h
│   └── db.h
├── src/              # 源文件
│   ├── main.c        # 事件循环与路由
│   ├── server.c      # socket / epoll 管理
│   ├── http.c        # HTTP 解析与响应
│   ├── utils.c       # 非阻塞设置与日志
│   └── db.c          # MySQL 连接与查询
├── Makefile
├── README.md
└── index.html

## 技术要点
- Epoll 边缘触发 + 非阻塞 I/O
- sendfile 零拷贝传输
- 手写 HTTP 请求解析
- MySQL C API 动态查询
- 模块化工程结构

## 数据库配置
项目依赖 MySQL，默认连接信息：
- 主机：localhost
- 用户：dev
- 密码：12345678
- 数据库：testdb

如需修改，请编辑 `src/db.c` 中的连接参数。

## 待完善
- 线程池处理业务逻辑
- Redis 缓存热点数据
- 支持 POST 请求
