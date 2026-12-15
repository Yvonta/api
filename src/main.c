#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "clone.h"
#include "config.h"
#include "credits.h"
#include "database.h"
#include "httpserver.h"
#include "jsonrpc.h"
#include "log.h"
#include "map.h"
#include "mollie.h"
#include "token.h"
#include "user.h"
#include "util.h"
#include "world.h"

/*
 * yvontaapi - the standalone Yvonta API in C.
 *
 *   yvontaapi [--config yvontaapi.conf]
 *       runs the server (schema first: schema/yvontaapi.sql)
 *   yvontaapi --create-maintainer <email> <password> <name> [--config ...]
 *       creates a maintainer row directly - maintainer signup
 *       is manual/approved in v1 (decided 2026-12-14)
 *   yvontaapi --create-apitoken <maintainer-email> <appname> [--config ...]
 *       issues that maintainer's first Api-Token by hand and
 *       prints it once (later tokens go through apitokencreate)
 */

static volatile sig_atomic_t stopflag = 0;

static void on_signal(int signum)
{
    (void)signum;
    stopflag = 1;
}

static const char *arg_value(int argc, char **argv, const char *name)
{
    for (int i = 1; i + 1 < argc; i++)
    {
        if (strcmp(argv[i], name) == 0) return argv[i + 1];
    }
    return NULL;
}

int logfun(char *msg)
{
  struct timespec ts;

  clock_gettime(CLOCK_REALTIME, &ts);

  struct tm *tminfo = localtime(&ts.tv_sec);

  char timebuf[32];
  strftime(timebuf, sizeof(timebuf), "[%Y-%m-%d %H:%M:%S", tminfo);

  int subsec = (int)(ts.tv_nsec / 100000);

  printf("%s:%04d] ", timebuf, subsec);
  printf("%s\n", msg);
  fflush(stdout);
  return 0;
}

/* The bootstrap companion of --create-maintainer: the first
 * Api-Token of a maintainer is issued by hand on the server
 * console (v1 has no self-service dashboard yet), exactly like
 * the dashboard would - shown once, stored hashed. */
static int create_apitoken(CONFIG *config, const char *email, const char *appname)
{
    UTIL *util = UTIL_CREATE();
    DATABASE *db = DATABASE_CREATE(config);
    if (!db)
    {
        fprintf(stderr, "could not connect to the database\n");
        UTIL_DESTROY(util);
        return 1;
    }
    char loweremail[254];
    UTIL_LOWER(util, loweremail, (int)sizeof(loweremail), email);
    MYSQL *conn = DATABASE_ACQUIRE(db);
    char maintainerid[32] = "";
    const char *params[1] = {loweremail};
    int rc = DATABASE_CELL(db, conn,
        "SELECT id FROM users WHERE email = ? AND type = 'maintainer'",
        1, params, NULL, maintainerid, (int)sizeof(maintainerid));
    if (rc != 0)
    {
        fprintf(stderr, "no maintainer with that email\n");
        DATABASE_RELEASE(db, conn);
        DATABASE_DESTROY(db);
        UTIL_DESTROY(util);
        return 1;
    }
    char token[65];
    if (UTIL_TOKENNEW(util, token) != 0)
    {
        fprintf(stderr, "random source failed\n");
        DATABASE_RELEASE(db, conn);
        DATABASE_DESTROY(db);
        UTIL_DESTROY(util);
        return 1;
    }
    char hash[65];
    UTIL_SHA256HEX(util, token, hash);
    const char *iparams[3] = {maintainerid, appname, hash};
    rc = DATABASE_EXEC(db, conn,
        "INSERT INTO apitokens (userid, appname, tokenhash, sandbox) VALUES (?, ?, UNHEX(?), 0)",
        3, iparams, NULL);
    long long tokenid = DATABASE_LASTINSERT(db, conn);
    DATABASE_RELEASE(db, conn);
    DATABASE_DESTROY(db);
    UTIL_DESTROY(util);
    if (rc != 0)
    {
        fprintf(stderr, "could not create Api-Token (database error %d)\n", rc);
        return 1;
    }
    printf("apitokenid=%lld apitoken=%s\n", tokenid, token);
    printf("store it now - it is shown once and cannot be recovered\n");
    return 0;
}

static int create_maintainer(CONFIG *config, const char *email,
                             const char *password, const char *name)
{
    UTIL *util = UTIL_CREATE();
    DATABASE *db = DATABASE_CREATE(config);
    if (!db)
    {
        fprintf(stderr, "could not connect to the database\n");
        UTIL_DESTROY(util);
        return 1;
    }
    char loweremail[254];
    UTIL_LOWER(util, loweremail, (int)sizeof(loweremail), email);
    char passwordhash[256];
    if (UTIL_PASSWORDHASH(util, password, passwordhash, (int)sizeof(passwordhash)) != 0)
    {
        fprintf(stderr, "password hashing failed\n");
        DATABASE_DESTROY(db);
        UTIL_DESTROY(util);
        return 1;
    }
    MYSQL *conn = DATABASE_ACQUIRE(db);
    const char *params[3] = {name, loweremail, passwordhash};
    int rc = DATABASE_EXEC(db, conn,
        "INSERT INTO users (type, name, email, passwordhash) VALUES ('maintainer', ?, ?, ?)",
        3, params, NULL);
    long long id = DATABASE_LASTINSERT(db, conn);
    DATABASE_RELEASE(db, conn);
    DATABASE_DESTROY(db);
    UTIL_DESTROY(util);
    if (rc == 1062)
    {
        fprintf(stderr, "email already registered\n");
        return 1;
    }
    if (rc != 0)
    {
        fprintf(stderr, "could not create maintainer (database error %d)\n", rc);
        return 1;
    }
    printf("maintainer created: users.id=%lld email=%s\n", id, loweremail);
    return 0;
}

int main(int argc, char **argv)
{
    const char *configpath = arg_value(argc, argv, "--config");
    if (!configpath) configpath = getenv("YVONTA_CONFIG");
    if (!configpath) configpath = "yvontaapi.conf";
    CONFIG *config = CONFIG_CREATE(configpath);

    int position = 0;
    int tokenposition = 0;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--create-maintainer") == 0) position = i;
        if (strcmp(argv[i], "--create-apitoken") == 0) tokenposition = i;
    }
    if (position > 0)
    {
        if (position + 3 >= argc)
        {
            fprintf(stderr, "usage: yvontaapi --create-maintainer <email> <password> <name>\n");
            CONFIG_DESTROY(config);
            return 1;
        }
        int rc = create_maintainer(config, argv[position + 1], argv[position + 2], argv[position + 3]);
        CONFIG_DESTROY(config);
        return rc;
    }
    if (tokenposition > 0)
    {
        if (tokenposition + 2 >= argc)
        {
            fprintf(stderr, "usage: yvontaapi --create-apitoken <maintainer-email> <appname>\n");
            CONFIG_DESTROY(config);
            return 1;
        }
        int rc = create_apitoken(config, argv[tokenposition + 1], argv[tokenposition + 2]);
        CONFIG_DESTROY(config);
        return rc;
    }

    LOG_CREATE(FALSE, FALSE, FALSE, logfun);
    UTIL *util = UTIL_CREATE();
    DATABASE *db = DATABASE_CREATE(config);
    if (!db)
    {
        E("main: database unavailable, exiting");
        UTIL_DESTROY(util);
        LOG_DESTROY();
        CONFIG_DESTROY(config);
        return 1;
    }
    USER *user = USER_CREATE(db, config, util);
    TOKEN *token = TOKEN_CREATE(db, config, util);
    CLONE *clone = CLONE_CREATE(db, config, util);
    WORLD *world = WORLD_CREATE(db, config, util);
    MAP *map = MAP_CREATE(db, config, util, world);
    MOLLIE *mollie = MOLLIE_CREATE(config);
    CREDITS *credits = CREDITS_CREATE(db, config, util, mollie);
    JSONRPC *jsonrpc = JSONRPC_CREATE(db, config, util, user, token, clone, world, map, credits);
    HTTPSERVER *server = HTTPSERVER_CREATE(config, jsonrpc, map, credits);
    if (HTTPSERVER_START(server) != 0)
    {
        E("main: could not start the HTTP server on port %d", config->port);
        return 1;
    }
    E("main: Yvonta API ready (db %s@%s:%d/%s)", config->dbuser, config->dbhost, config->dbport, config->dbname);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    while (!stopflag) sleep(1);

    E("main: shutting down");
    HTTPSERVER_DESTROY(server);
    JSONRPC_DESTROY(jsonrpc);
    CREDITS_DESTROY(credits);
    MOLLIE_DESTROY(mollie);
    MAP_DESTROY(map);
    WORLD_DESTROY(world);
    CLONE_DESTROY(clone);
    TOKEN_DESTROY(token);
    USER_DESTROY(user);
    DATABASE_DESTROY(db);
    UTIL_DESTROY(util);
    LOG_DESTROY();
    CONFIG_DESTROY(config);
    return 0;
}
