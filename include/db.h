#ifndef DB_H
#define DB_H

/* 启动后台刷新线程；不等待数据库连通。成功返回 0。 */
int db_start(void);

/* 返回缓存 JSON 的副本；数据库未连接/无缓存时返回 NULL。 */
char *db_get_users_json(void);

/* 停止后台线程并释放资源。 */
void db_stop(void);

#endif
