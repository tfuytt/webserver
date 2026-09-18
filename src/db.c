#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <mysql/mysql.h>

#include "db.h"
#include "json.h"

#define JSON_MAX_BYTES (1024 * 1024)
#define DB_CONNECT_TIMEOUT 2
#define DB_IO_TIMEOUT 5
#define DB_RETRY_SECONDS 5

typedef struct
{
    char host[256];
    char user[128];
    char password[256];
    char name[128];
    unsigned int port;
    int refresh_seconds;
} db_config_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static int g_thread_started;
static volatile int g_stop;

static db_config_t g_cfg;
static char *g_cache;
static int g_connected;

/* 以下状态只由刷新线程读写 */
static int g_logged_connected;
static int g_logged_failure;

static void env_str(const char *name, const char *def, char *dst, size_t cap)
{
    const char *value = getenv(name);
    if (value == NULL)
        value = def;

    size_t len = strlen(value);
    if (len >= cap)
        len = cap - 1;
    memcpy(dst, value, len);
    dst[len] = '\0';
}

static int env_int(const char *name, int def, int min, int max)
{
    const char *value = getenv(name);
    if (value == NULL || *value == '\0')
        return def;

    char *end = NULL;
    errno = 0;
    long v = strtol(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || v < min || v > max)
    {
        fprintf(stderr, "无效 %s=%s，使用默认值 %d\n", name, value, def);
        return def;
    }
    return (int)v;
}

static void db_config_load(void)
{
    env_str("DB_HOST", "localhost", g_cfg.host, sizeof(g_cfg.host));
    env_str("DB_USER", "dev", g_cfg.user, sizeof(g_cfg.user));
    env_str("DB_PASSWORD", "", g_cfg.password, sizeof(g_cfg.password));
    env_str("DB_NAME", "testdb", g_cfg.name, sizeof(g_cfg.name));
    g_cfg.port = (unsigned int)env_int("DB_PORT", 3306, 1, 65535);
    g_cfg.refresh_seconds = env_int("DB_REFRESH_INTERVAL", 5, 1, 3600);
}

static void sleep_interruptible(int seconds)
{
    for (int i = 0; i < seconds * 10 && !g_stop; i++)
        usleep(100000);
}

static MYSQL *db_connect(void)
{
    MYSQL *conn = mysql_init(NULL);
    if (conn == NULL)
        return NULL;

    unsigned int connect_timeout = DB_CONNECT_TIMEOUT;
    unsigned int io_timeout = DB_IO_TIMEOUT;
    mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &connect_timeout);
    mysql_options(conn, MYSQL_OPT_READ_TIMEOUT, &io_timeout);
    mysql_options(conn, MYSQL_OPT_WRITE_TIMEOUT, &io_timeout);

    if (mysql_real_connect(conn, g_cfg.host, g_cfg.user, g_cfg.password,
                           g_cfg.name, g_cfg.port, NULL, 0) == NULL)
    {
        if (!g_logged_failure)
        {
            fprintf(stderr, "MySQL 连接失败: %s（每 %ds 重试）\n",
                    mysql_error(conn), DB_RETRY_SECONDS);
            g_logged_failure = 1;
        }
        mysql_close(conn);
        return NULL;
    }

    g_logged_failure = 0;
    return conn;
}

static int append_number_or_null(json_buf_t *b, const char *value)
{
    if (value == NULL)
        return json_buf_append_raw(b, "null");

    char *end = NULL;
    errno = 0;
    long long v = strtoll(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0')
        return json_buf_append_raw(b, "null");

    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", v);
    if (n < 0 || (size_t)n >= sizeof(tmp))
        return -1;
    return json_buf_append_raw(b, tmp);
}

static char *db_query_users(MYSQL *conn)
{
    if (mysql_query(conn, "SELECT id, name, age FROM users") != 0)
        return NULL;

    MYSQL_RES *result = mysql_store_result(conn);
    if (result == NULL)
        return NULL;

    json_buf_t b;
    json_buf_init(&b, JSON_MAX_BYTES);

    if (json_buf_append_raw(&b, "[") < 0)
        goto fail;

    int first = 1;
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(result)) != NULL)
    {
        if (!first && json_buf_append_raw(&b, ",") < 0)
            goto fail;
        first = 0;

        if (json_buf_append_raw(&b, "{\"id\":") < 0 ||
            append_number_or_null(&b, row[0]) < 0 ||
            json_buf_append_raw(&b, ",\"name\":") < 0)
            goto fail;

        if (row[1] == NULL)
        {
            if (json_buf_append_raw(&b, "null") < 0)
                goto fail;
        }
        else if (json_buf_append_escaped(&b, row[1]) < 0)
        {
            goto fail;
        }

        if (json_buf_append_raw(&b, ",\"age\":") < 0 ||
            append_number_or_null(&b, row[2]) < 0 ||
            json_buf_append_raw(&b, "}") < 0)
            goto fail;
    }

    if (json_buf_append_raw(&b, "]") < 0)
        goto fail;

    mysql_free_result(result);
    {
        char *json = json_buf_take(&b);
        if (json == NULL)
            json_buf_free(&b);
        return json;
    }

fail:
    json_buf_free(&b);
    mysql_free_result(result);
    return NULL;
}

static void *db_thread(void *arg)
{
    (void)arg;

    if (mysql_thread_init() != 0)
    {
        fprintf(stderr, "mysql_thread_init 失败\n");
        return NULL;
    }

    MYSQL *conn = NULL;
    while (!g_stop)
    {
        if (conn == NULL)
        {
            conn = db_connect();
            if (conn == NULL)
            {
                sleep_interruptible(DB_RETRY_SECONDS);
                continue;
            }
        }

        char *json = db_query_users(conn);
        if (json == NULL)
        {
            if (g_logged_connected)
            {
                fprintf(stderr, "MySQL 查询失败，准备重连\n");
                g_logged_connected = 0;
            }
            mysql_close(conn);
            conn = NULL;

            pthread_mutex_lock(&g_lock);
            g_connected = 0;
            pthread_mutex_unlock(&g_lock);

            sleep_interruptible(DB_RETRY_SECONDS);
            continue;
        }

        pthread_mutex_lock(&g_lock);
        free(g_cache);
        g_cache = json;
        g_connected = 1;
        pthread_mutex_unlock(&g_lock);

        if (!g_logged_connected)
        {
            fprintf(stderr, "MySQL 连接成功，/users 缓存已更新\n");
            g_logged_connected = 1;
        }

        sleep_interruptible(g_cfg.refresh_seconds);
    }

    if (conn != NULL)
        mysql_close(conn);
    mysql_thread_end();
    return NULL;
}

int db_start(void)
{
    if (g_thread_started)
        return 0;

    db_config_load();

    if (g_cfg.password[0] == '\0')
        fprintf(stderr, "警告: DB_PASSWORD 未设置，/users 可能返回 503\n");

    if (mysql_library_init(0, NULL, NULL) != 0)
    {
        fprintf(stderr, "mysql_library_init 失败\n");
        return -1;
    }

    g_stop = 0;
    int rc = pthread_create(&g_thread, NULL, db_thread, NULL);
    if (rc != 0)
    {
        fprintf(stderr, "创建 MySQL 刷新线程失败: %s\n", strerror(rc));
        mysql_library_end();
        return -1;
    }

    g_thread_started = 1;
    fprintf(stderr,
            "MySQL 后台刷新已启动 (host=%s port=%u db=%s user=%s interval=%ds)\n",
            g_cfg.host, g_cfg.port, g_cfg.name, g_cfg.user,
            g_cfg.refresh_seconds);
    return 0;
}

char *db_get_users_json(void)
{
    pthread_mutex_lock(&g_lock);
    char *copy = NULL;
    if (g_connected && g_cache != NULL)
        copy = strdup(g_cache);
    pthread_mutex_unlock(&g_lock);
    return copy;
}

void db_stop(void)
{
    if (!g_thread_started)
        return;

    g_stop = 1;
    pthread_join(g_thread, NULL);
    g_thread_started = 0;

    pthread_mutex_lock(&g_lock);
    free(g_cache);
    g_cache = NULL;
    g_connected = 0;
    pthread_mutex_unlock(&g_lock);

    mysql_library_end();
}
