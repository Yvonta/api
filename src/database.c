#include "database.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

static MYSQL *connect_one(CONFIG *config)
{
    MYSQL *conn = mysql_init(NULL);
    if (!conn) return NULL;
    unsigned int timeout = 10;
    mysql_options(conn, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    if (!mysql_real_connect(conn, config->dbhost, config->dbuser,
                            config->dbpass, config->dbname,
                            (unsigned int)config->dbport, NULL, 0))
    {
        E("database: connect failed: %s", mysql_error(conn));
        mysql_close(conn);
        return NULL;
    }
    mysql_set_character_set(conn, "utf8mb4");
    /* datamodel section 5: all timestamps in UTC */
    mysql_query(conn, "SET time_zone = '+00:00'");
    return conn;
}

DATABASE *DATABASE_CREATE(CONFIG *config)
{
    DATABASE *v = (DATABASE *)calloc(1, sizeof(DATABASE));
    if (!v) return NULL;
    v->config = config;
    v->pool = config->dbpool > 0 ? config->dbpool : 8;
    v->conns = (MYSQL **)calloc((size_t)v->pool, sizeof(MYSQL *));
    v->inuse = (int *)calloc((size_t)v->pool, sizeof(int));
    v->lastaffected = (long long *)calloc((size_t)v->pool, sizeof(long long));
    pthread_mutex_t *lock = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    pthread_cond_t *cond = (pthread_cond_t *)malloc(sizeof(pthread_cond_t));
    pthread_mutex_init(lock, NULL);
    pthread_cond_init(cond, NULL);
    v->lock = lock;
    v->cond = cond;
    for (int i = 0; i < v->pool; i++)
    {
        v->conns[i] = connect_one(config);
        if (!v->conns[i])
        {
            E("database: could not open pooled connection %d", i);
            DATABASE_DESTROY(v);
            return NULL;
        }
    }
    return v;
}

void DATABASE_DESTROY(DATABASE *v)
{
    if (!v) return;
    if (v->conns)
    {
        for (int i = 0; i < v->pool; i++)
        {
            if (v->conns[i]) mysql_close(v->conns[i]);
        }
        free(v->conns);
    }
    free(v->inuse);
    free(v->lastaffected);
    if (v->lock)
    {
        pthread_mutex_destroy((pthread_mutex_t *)v->lock);
        free(v->lock);
    }
    if (v->cond)
    {
        pthread_cond_destroy((pthread_cond_t *)v->cond);
        free(v->cond);
    }
    free(v);
}

MYSQL *DATABASE_ACQUIRE(DATABASE *v)
{
    pthread_mutex_t *lock = (pthread_mutex_t *)v->lock;
    pthread_cond_t *cond = (pthread_cond_t *)v->cond;
    pthread_mutex_lock(lock);
    for (;;)
    {
        for (int i = 0; i < v->pool; i++)
        {
            if (!v->inuse[i])
            {
                v->inuse[i] = 1;
                MYSQL *conn = v->conns[i];
                pthread_mutex_unlock(lock);
                /* pooled connections can have gone stale */
                if (mysql_ping(conn) != 0)
                {
                    mysql_close(conn);
                    conn = connect_one(v->config);
                    pthread_mutex_lock(lock);
                    v->conns[i] = conn;
                    pthread_mutex_unlock(lock);
                }
                return conn;
            }
        }
        pthread_cond_wait(cond, lock);
    }
}

void DATABASE_RELEASE(DATABASE *v, MYSQL *conn)
{
    pthread_mutex_t *lock = (pthread_mutex_t *)v->lock;
    pthread_cond_t *cond = (pthread_cond_t *)v->cond;
    pthread_mutex_lock(lock);
    for (int i = 0; i < v->pool; i++)
    {
        if (v->conns[i] == conn) v->inuse[i] = 0;
    }
    pthread_cond_signal(cond);
    pthread_mutex_unlock(lock);
}

static MYSQL_STMT *prepare(DATABASE *v, MYSQL *conn, const char *sql,
                           int nparams, const char **params, const int *isnull,
                           MYSQL_BIND **outbinds)
{
    (void)v;
    *outbinds = NULL;
    MYSQL_STMT *stmt = mysql_stmt_init(conn);
    if (!stmt) return NULL;
    if (mysql_stmt_prepare(stmt, sql, (unsigned long)strlen(sql)) != 0)
    {
        mysql_stmt_close(stmt);
        return NULL;
    }
    if (nparams > 0)
    {
        /* one allocation: binds first, lengths right behind them,
         * so free_binds() only ever frees the one block */
        MYSQL_BIND *binds = (MYSQL_BIND *)calloc(1,
            sizeof(MYSQL_BIND) * (size_t)nparams +
            sizeof(unsigned long) * (size_t)nparams);
        unsigned long *lengths = (unsigned long *)((char *)binds +
            sizeof(MYSQL_BIND) * (size_t)nparams);
        for (int i = 0; i < nparams; i++)
        {
            if (isnull && isnull[i])
            {
                binds[i].buffer_type = MYSQL_TYPE_NULL;
            }
            else
            {
                binds[i].buffer_type = MYSQL_TYPE_STRING;
                binds[i].buffer = (void *)(params ? params[i] : "");
                lengths[i] = params && params[i] ? (unsigned long)strlen(params[i]) : 0;
                binds[i].length = &lengths[i];
            }
        }
        if (mysql_stmt_bind_param(stmt, binds) != 0)
        {
            free(binds);
            mysql_stmt_close(stmt);
            return NULL;
        }
        *outbinds = binds;
    }
    return stmt;
}

static void free_binds(MYSQL_BIND *binds)
{
    free(binds);
}

int DATABASE_EXEC(DATABASE *v, MYSQL *conn, const char *sql,
                  int nparams, const char **params, const int *isnull)
{
    MYSQL_BIND *binds = NULL;
    MYSQL_STMT *stmt = prepare(v, conn, sql, nparams, params, isnull, &binds);
    if (!stmt) return -1;
    int rc = 0;
    if (mysql_stmt_execute(stmt) != 0) rc = (int)mysql_stmt_errno(stmt);
    /* mysql_affected_rows() does not reflect prepared statements;
     * keep the statement's own count per pooled connection */
    for (int i = 0; i < v->pool; i++)
    {
        if (v->conns[i] == conn)
            v->lastaffected[i] = (long long)mysql_stmt_affected_rows(stmt);
    }
    free_binds(binds);
    mysql_stmt_close(stmt);
    return rc;
}

DATABASE_ROWS *DATABASE_SELECT(DATABASE *v, MYSQL *conn, const char *sql,
                               int nparams, const char **params, const int *isnull)
{
    MYSQL_BIND *binds = NULL;
    MYSQL_STMT *stmt = prepare(v, conn, sql, nparams, params, isnull, &binds);
    if (!stmt) return NULL;
    if (mysql_stmt_execute(stmt) != 0)
    {
        free_binds(binds);
        mysql_stmt_close(stmt);
        return NULL;
    }
    my_bool updatemax = 1;
    mysql_stmt_attr_set(stmt, STMT_ATTR_UPDATE_MAX_LENGTH, &updatemax);
    if (mysql_stmt_store_result(stmt) != 0)
    {
        free_binds(binds);
        mysql_stmt_close(stmt);
        return NULL;
    }
    MYSQL_RES *meta = mysql_stmt_result_metadata(stmt);
    if (!meta)
    {
        free_binds(binds);
        mysql_stmt_close(stmt);
        return NULL;
    }
    int cols = (int)mysql_num_fields(meta);
    MYSQL_FIELD *fields = mysql_fetch_fields(meta);

    MYSQL_BIND *outbind = (MYSQL_BIND *)calloc((size_t)cols, sizeof(MYSQL_BIND));
    char **buffers = (char **)calloc((size_t)cols, sizeof(char *));
    unsigned long *lengths = (unsigned long *)calloc((size_t)cols, sizeof(unsigned long));
    my_bool *nulls = (my_bool *)calloc((size_t)cols, sizeof(my_bool));
    my_bool *errors = (my_bool *)calloc((size_t)cols, sizeof(my_bool));
    for (int i = 0; i < cols; i++)
    {
        unsigned long size = fields[i].max_length + 1;
        if (size < 64) size = 64;
        buffers[i] = (char *)malloc(size);
        outbind[i].buffer_type = MYSQL_TYPE_STRING;
        outbind[i].buffer = buffers[i];
        outbind[i].buffer_length = size;
        outbind[i].length = &lengths[i];
        outbind[i].is_null = &nulls[i];
        outbind[i].error = &errors[i];
    }
    mysql_stmt_bind_result(stmt, outbind);

    DATABASE_ROWS *rows = (DATABASE_ROWS *)calloc(1, sizeof(DATABASE_ROWS));
    rows->cols = cols;
    int capacity = 0;
    for (;;)
    {
        int fetch = mysql_stmt_fetch(stmt);
        if (fetch == MYSQL_NO_DATA) break;
        if (fetch == 1) break;
        if (rows->rows >= capacity)
        {
            capacity = capacity ? capacity * 2 : 16;
            rows->cells = (char ***)realloc(rows->cells, sizeof(char **) * (size_t)capacity);
        }
        char **row = (char **)calloc((size_t)cols, sizeof(char *));
        for (int i = 0; i < cols; i++)
        {
            if (nulls[i])
            {
                row[i] = NULL;
            }
            else
            {
                /* a truncated column (geometry can be 2 MB) is
                 * refetched in full */
                if (errors[i])
                {
                    unsigned long need = lengths[i];
                    char *big = (char *)malloc(need + 1);
                    MYSQL_BIND one;
                    memset(&one, 0, sizeof(one));
                    one.buffer_type = MYSQL_TYPE_STRING;
                    one.buffer = big;
                    one.buffer_length = need + 1;
                    one.length = &lengths[i];
                    mysql_stmt_fetch_column(stmt, &one, (unsigned int)i, 0);
                    big[need] = '\0';
                    row[i] = big;
                }
                else
                {
                    buffers[i][lengths[i]] = '\0';
                    row[i] = strdup(buffers[i]);
                }
            }
        }
        rows->cells[rows->rows++] = row;
    }

    for (int i = 0; i < cols; i++) free(buffers[i]);
    free(buffers);
    free(lengths);
    free(nulls);
    free(errors);
    free(outbind);
    mysql_free_result(meta);
    free_binds(binds);
    mysql_stmt_close(stmt);
    return rows;
}

void DATABASE_ROWSFREE(DATABASE *v, DATABASE_ROWS *rows)
{
    (void)v;
    if (!rows) return;
    for (int r = 0; r < rows->rows; r++)
    {
        for (int c = 0; c < rows->cols; c++) free(rows->cells[r][c]);
        free(rows->cells[r]);
    }
    free(rows->cells);
    free(rows);
}

int DATABASE_CELL(DATABASE *v, MYSQL *conn, const char *sql,
                  int nparams, const char **params, const int *isnull,
                  char *out, int out_size)
{
    DATABASE_ROWS *rows = DATABASE_SELECT(v, conn, sql, nparams, params, isnull);
    if (!rows) return -1;
    int rc = 1;
    if (rows->rows > 0 && rows->cols > 0)
    {
        snprintf(out, (size_t)out_size, "%s", rows->cells[0][0] ? rows->cells[0][0] : "");
        rc = 0;
    }
    DATABASE_ROWSFREE(v, rows);
    return rc;
}

long long DATABASE_LASTINSERT(DATABASE *v, MYSQL *conn)
{
    (void)v;
    return (long long)mysql_insert_id(conn);
}

long long DATABASE_AFFECTED(DATABASE *v, MYSQL *conn)
{
    for (int i = 0; i < v->pool; i++)
    {
        if (v->conns[i] == conn) return v->lastaffected[i];
    }
    return (long long)mysql_affected_rows(conn);
}

const char *DATABASE_LASTERROR(DATABASE *v, MYSQL *conn)
{
    (void)v;
    return mysql_error(conn);
}

int DATABASE_BEGIN(DATABASE *v, MYSQL *conn)
{
    return DATABASE_EXEC(v, conn, "START TRANSACTION", 0, NULL, NULL);
}

int DATABASE_COMMIT(DATABASE *v, MYSQL *conn)
{
    return DATABASE_EXEC(v, conn, "COMMIT", 0, NULL, NULL);
}

int DATABASE_ROLLBACK(DATABASE *v, MYSQL *conn)
{
    return DATABASE_EXEC(v, conn, "ROLLBACK", 0, NULL, NULL);
}

int DATABASE_AUDIT(DATABASE *v, MYSQL *conn, const char *kind,
                   long long userid, long long apitokenid,
                   const char *action, const char *scopekey,
                   const char *target, const char *detailjson)
{
    char useridtext[32];
    char tokenidtext[32];
    snprintf(useridtext, sizeof(useridtext), "%lld", userid);
    snprintf(tokenidtext, sizeof(tokenidtext), "%lld", apitokenid);
    const char *params[8] = {kind, useridtext, tokenidtext, action,
                             scopekey, target, detailjson, NULL};
    int isnull[8] = {0, userid < 0, apitokenid < 0, 0,
                     scopekey ? 0 : 1, target ? 0 : 1, detailjson ? 0 : 1, 0};
    return DATABASE_EXEC(v, conn,
        "INSERT INTO log (kind, userid, apitokenid, action, scopekey, target, detail) "
        "VALUES (?, ?, ?, ?, ?, ?, ?)",
        7, params, isnull);
}
