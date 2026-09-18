#ifndef CONN_H
#define CONN_H

#include <time.h>

typedef struct conn conn_t;

/* 打开 docroot（需为目录）；成功返回 0。 */
int conn_init(const char *docroot);
void conn_cleanup(void);

conn_t *conn_create(int epfd, int fd, const char *client_ip);
void conn_destroy(conn_t *c);
void conn_destroy_all(void);

/* 驱动一个连接：0 = 继续等待事件，1 = 关闭，-1 = 出错。 */
int conn_drive(conn_t *c);

int conn_count(void);
void conn_sweep(time_t now, int idle_timeout);

#endif
