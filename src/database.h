#pragma once

/*
 * database - MariaDB access for the Yvonta API.
 *
 * A small connection pool over libmariadb. Every query with user
 * input is a prepared statement with bound parameters - no
 * string-built SQL anywhere (datamodel section 7). Hash columns
 * (BINARY(32)) are always read with HEX() and written with
 * UNHEX(?) so this layer only ever moves text.
 *
 * Transactions are explicit on one acquired connection:
 * DATABASE_BEGIN / DATABASE_COMMIT / DATABASE_ROLLBACK.
 *
 * Also writes the `log` table (failed logins + audit,
 * datamodel section 3.7) via DATABASE_AUDIT - never with
 * credential values in it.
 */

#include <mysql.h>

#include "config.h"

typedef struct {
    char ***cells; /* cells[row][col]; a NULL cell is a SQL NULL */
    int rows;
    int cols;
} DATABASE_ROWS;

typedef struct {
    CONFIG *config;
    MYSQL **conns;
    int *inuse;
    long long *lastaffected; /* per pooled connection, set by DATABASE_EXEC */
    int pool;
    void *lock; /* pthread_mutex_t, opaque here */
    void *cond; /* pthread_cond_t, opaque here */
} DATABASE;

DATABASE *DATABASE_CREATE(CONFIG *config);
void DATABASE_DESTROY(DATABASE *v);

/* Takes a pooled connection (blocks while all are busy). The
 * caller returns it with DATABASE_RELEASE on the same thread
 * path; a connection inside a transaction must be released by
 * the code that began it. */
MYSQL *DATABASE_ACQUIRE(DATABASE *v);
void DATABASE_RELEASE(DATABASE *v, MYSQL *conn);

/* Runs a prepared statement without a result set. Params are
 * text (isnull[i] != 0 sends SQL NULL instead). Returns 0 on
 * success or the MariaDB error number (1062 = duplicate key). */
int DATABASE_EXEC(DATABASE *v, MYSQL *conn, const char *sql,
                  int nparams, const char **params, const int *isnull);

/* Runs a prepared SELECT and returns all rows as text.
 * NULL on error (see DATABASE_LASTERROR). Free with
 * DATABASE_ROWSFREE. */
DATABASE_ROWS *DATABASE_SELECT(DATABASE *v, MYSQL *conn, const char *sql,
                               int nparams, const char **params, const int *isnull);
void DATABASE_ROWSFREE(DATABASE *v, DATABASE_ROWS *rows);

/* Convenience single-cell read: first row, first column of a
 * SELECT, copied to out. Returns 0 ok, 1 no row, -1 error. */
int DATABASE_CELL(DATABASE *v, MYSQL *conn, const char *sql,
                  int nparams, const char **params, const int *isnull,
                  char *out, int out_size);

long long DATABASE_LASTINSERT(DATABASE *v, MYSQL *conn);
long long DATABASE_AFFECTED(DATABASE *v, MYSQL *conn);
const char *DATABASE_LASTERROR(DATABASE *v, MYSQL *conn);

int DATABASE_BEGIN(DATABASE *v, MYSQL *conn);
int DATABASE_COMMIT(DATABASE *v, MYSQL *conn);
int DATABASE_ROLLBACK(DATABASE *v, MYSQL *conn);

/* Inserts one row into the `log` table. kind is "authfail" or
 * "audit"; userid/apitokenid of -1 become NULL. scopekey must
 * never be a raw credential (hash or numeric id only). */
int DATABASE_AUDIT(DATABASE *v, MYSQL *conn, const char *kind,
                   long long userid, long long apitokenid,
                   const char *action, const char *scopekey,
                   const char *target, const char *detailjson);
