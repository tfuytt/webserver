#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mysql/mysql.h>
#include "db.h"

static MYSQL *conn;

int db_init()
{
    conn = mysql_init(NULL);
    if (conn == NULL)
        return -1;
    if (mysql_real_connect(conn, "localhost", "dev", "12345678", "testdb", 0, NULL, 0) == NULL)
    {
        printf("MySQL 连接失败: %s\n", mysql_error(conn));
        return -1;
    }
    printf("MySQL 连接成功\n");
    return 0;
}

char *db_get_users_json()
{
    if (mysql_query(conn, "SELECT id, name, age FROM users"))
    {
        return strdup("{\"error\":\"query failed\"}");
    }
    MYSQL_RES *result = mysql_store_result(conn);
    if (result == NULL)
        return strdup("{\"error\":\"no result\"}");

    char *json = (char *)malloc(10240);
    strcpy(json, "[");

    MYSQL_ROW row;
    int first = 1;
    while ((row = mysql_fetch_row(result)))
    {
        if (!first)
            strcat(json, ",");
        first = 0;
        char item[256];
        snprintf(item, sizeof(item), "{\"id\":%s,\"name\":\"%s\",\"age\":%s}",
                 row[0], row[1], row[2]);
        strcat(json, item);
    }
    strcat(json, "]");
    mysql_free_result(result);
    return json;
}

void db_close()
{
    if (conn)
        mysql_close(conn);
}