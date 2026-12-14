#include "user.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

static const char *pstr(cJSON *params, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item || !cJSON_IsString(item)) return NULL;
    return item->valuestring;
}

static int fail(char *message, int message_size, int code, const char *text)
{
    snprintf(message, (size_t)message_size, "%s", text);
    return code;
}

USER *USER_CREATE(DATABASE *db, CONFIG *config, UTIL *util)
{
    USER *v = (USER *)calloc(1, sizeof(USER));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    return v;
}

void USER_DESTROY(USER *v)
{
    free(v);
}

/* Creates a login session row (30 days, decided 2026-12-14) and
 * returns the raw sessionid in out - shown once, only its hash
 * is stored. */
static int create_session(USER *v, MYSQL *conn, long long userid, char *out)
{
    if (UTIL_TOKENNEW(v->util, out) != 0) return -1;
    char hash[65];
    UTIL_SHA256HEX(v->util, out, hash);
    char useridtext[32];
    snprintf(useridtext, sizeof(useridtext), "%lld", userid);
    const char *params[2] = {useridtext, hash};
    return DATABASE_EXEC(v->db, conn,
        "INSERT INTO sessions (userid, sessionhash, expiresat) "
        "VALUES (?, UNHEX(?), NOW() + INTERVAL 30 DAY)",
        2, params, NULL);
}

long long USER_VALIDATESESSION(USER *v, const char *sessionid, char *typeout, int typeout_size)
{
    if (!sessionid || strlen(sessionid) < 16) return 0;
    char hash[65];
    UTIL_SHA256HEX(v->util, sessionid, hash);
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    const char *params[1] = {hash};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT u.id, u.type FROM sessions s JOIN users u ON u.id = s.userid "
        "WHERE s.sessionhash = UNHEX(?) AND s.revokedat IS NULL "
        "AND s.expiresat > NOW() AND u.status = 'active' AND u.deletedat IS NULL",
        1, params, NULL);
    long long id = 0;
    if (rows && rows->rows > 0)
    {
        id = strtoll(rows->cells[0][0], NULL, 10);
        if (typeout) snprintf(typeout, (size_t)typeout_size, "%s", rows->cells[0][1]);
    }
    if (rows) DATABASE_ROWSFREE(v->db, rows);
    DATABASE_RELEASE(v->db, conn);
    return id;
}

static int account_result(USER *v, MYSQL *conn, long long userid,
                          const char *email, const char *type, const char *name,
                          cJSON **data, char *message, int message_size)
{
    char sessionid[65];
    if (create_session(v, conn, userid, sessionid) != 0)
        return fail(message, message_size, 1500, "could not create session");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "userid", (double)userid);
    cJSON_AddStringToObject(*data, "email", email);
    cJSON_AddStringToObject(*data, "sessionid", sessionid);
    cJSON_AddStringToObject(*data, "role", type);
    cJSON_AddStringToObject(*data, "name", name);
    return 0;
}

int USER_REGISTER(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    const char *emailraw = pstr(params, "email");
    const char *password = pstr(params, "password");
    const char *name = pstr(params, "name");
    const char *gender = pstr(params, "gender");
    const char *birthdate = pstr(params, "birthdate");
    const char *type = pstr(params, "type");
    if (!emailraw || !strchr(emailraw, '@')) return fail(message, message_size, 1001, "valid email required");
    if (!password || strlen(password) < 8) return fail(message, message_size, 1001, "password of at least 8 characters required");
    if (!name || !*name) return fail(message, message_size, 1001, "name required");
    if (!type) type = "user";
    if (strcmp(type, "maintainer") == 0 && !v->config->allowmaintainerregister)
        return fail(message, message_size, 1403, "maintainer signup is manual in v1");
    if (strcmp(type, "maintainer") != 0 && strcmp(type, "user") != 0)
        return fail(message, message_size, 1001, "type must be maintainer or user");

    char email[254];
    UTIL_LOWER(v->util, email, (int)sizeof(email), emailraw);
    char passwordhash[256];
    if (UTIL_PASSWORDHASH(v->util, password, passwordhash, (int)sizeof(passwordhash)) != 0)
        return fail(message, message_size, 1500, "password hashing failed");

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    const char *iparams[6] = {type, name, email, passwordhash, gender, birthdate};
    int isnull[6] = {0, 0, 0, 0, gender ? 0 : 1, birthdate ? 0 : 1};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO users (type, name, email, passwordhash, gender, birthdate) "
        "VALUES (?, ?, ?, ?, ?, ?)",
        6, iparams, isnull);
    if (rc == 1062)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1409, "email already registered");
    }
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not register");
    }
    long long userid = DATABASE_LASTINSERT(v->db, conn);
    int result = account_result(v, conn, userid, email, type, name, data, message, message_size);
    DATABASE_RELEASE(v->db, conn);
    if (result == 0) E("user: registered users.id=%lld type=%s", userid, type);
    return result;
}

int USER_LOGIN(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    const char *emailraw = pstr(params, "email");
    const char *password = pstr(params, "password");
    if (!emailraw || !password) return fail(message, message_size, 1001, "email and password required");
    char email[254];
    UTIL_LOWER(v->util, email, (int)sizeof(email), emailraw);

    /* lockout scope: a hash of the email, never the raw address
     * in the log table's scopekey beyond this hash */
    char scopekey[65];
    UTIL_SHA256HEX(v->util, email, scopekey);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char fails[32];
    const char *fparams[1] = {scopekey};
    if (DATABASE_CELL(v->db, conn,
            "SELECT COUNT(*) FROM log WHERE kind = 'authfail' AND action = 'login' "
            "AND scopekey = ? AND createdat > NOW() - INTERVAL 15 MINUTE",
            1, fparams, NULL, fails, (int)sizeof(fails)) == 0 &&
        strtoll(fails, NULL, 10) >= 10)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1429, "too many failed logins, try again later");
    }

    const char *iparams[1] = {email};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, type, name, passwordhash, status FROM users "
        "WHERE email = ? AND type IN ('maintainer','user') AND deletedat IS NULL",
        1, iparams, NULL);
    long long userid = 0;
    char type[16] = "";
    char name[129] = "";
    int ok = 0;
    if (rows && rows->rows > 0)
    {
        userid = strtoll(rows->cells[0][0], NULL, 10);
        snprintf(type, sizeof(type), "%s", rows->cells[0][1]);
        snprintf(name, sizeof(name), "%s", rows->cells[0][2]);
        const char *stored = rows->cells[0][3];
        const char *status = rows->cells[0][4];
        if (stored && strcmp(status, "active") == 0 &&
            UTIL_PASSWORDVERIFY(v->util, password, stored)) ok = 1;
    }
    if (rows) DATABASE_ROWSFREE(v->db, rows);
    if (!ok)
    {
        DATABASE_AUDIT(v->db, conn, "authfail", userid > 0 ? userid : -1,
                       auth->apitokenid, "login", scopekey, NULL, NULL);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1401, "email or password not correct");
    }
    int result = account_result(v, conn, userid, email, type, name, data, message, message_size);
    DATABASE_RELEASE(v->db, conn);
    return result;
}

int USER_LOGOUT(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "not logged in");
    char hash[65];
    UTIL_SHA256HEX(v->util, auth->sessionraw, hash);
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    const char *iparams[1] = {hash};
    DATABASE_EXEC(v->db, conn,
        "UPDATE sessions SET revokedat = NOW() WHERE sessionhash = UNHEX(?) AND revokedat IS NULL",
        1, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(*data, "loggedout", 1);
    return 0;
}

int USER_ISLOGGEDIN(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)v;
    (void)params;
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "not logged in");
    *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(*data, "loggedin", 1);
    cJSON_AddNumberToObject(*data, "userid", (double)auth->sessionuserid);
    cJSON_AddStringToObject(*data, "role", auth->sessiontype);
    return 0;
}

int USER_BALANCE(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    const char *iparams[1] = {maintainertext};
    char balance[32];
    int rc = DATABASE_CELL(v->db, conn,
        "SELECT balancecredits FROM users WHERE id = ? AND type = 'maintainer'",
        1, iparams, NULL, balance, (int)sizeof(balance));
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "balance", strtod(balance, NULL));
    return 0;
}

int USER_USERSTATS(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char total[32] = "0";
    char online[32] = "0";
    DATABASE_CELL(v->db, conn, "SELECT COUNT(*) FROM users WHERE deletedat IS NULL",
                  0, NULL, NULL, total, (int)sizeof(total));
    /* "online" here is live login sessions; who is playing is
     * Axon live state and not known to this API (datamodel 6) */
    DATABASE_CELL(v->db, conn,
                  "SELECT COUNT(DISTINCT userid) FROM sessions WHERE revokedat IS NULL AND expiresat > NOW()",
                  0, NULL, NULL, online, (int)sizeof(online));
    DATABASE_RELEASE(v->db, conn);
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "userstotal", strtod(total, NULL));
    cJSON_AddNumberToObject(*data, "usersonline", strtod(online, NULL));
    cJSON_AddNumberToObject(*data, "usersplaying", 0);
    return 0;
}

int USER_PRESONA(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    const char *name = pstr(params, "name");
    if (!name) return fail(message, message_size, 1001, "name required");
    /* invars are accepted and ignored: Brains renders the prompt */
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    const char *iparams[2] = {maintainertext, name};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT o.name, cl.name, IFNULL(cl.roletext, ''), IFNULL(cl.voiceid, '') "
        "FROM users cl JOIN users o ON o.id = cl.ownerid "
        "WHERE cl.type = 'clone' AND cl.ownerid = ? AND cl.name = ? AND cl.deletedat IS NULL",
        2, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    if (rows->rows == 0)
    {
        DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1404, "presona not found");
    }
    *data = cJSON_CreateObject();
    cJSON_AddStringToObject(*data, "owner", rows->cells[0][0]);
    cJSON_AddStringToObject(*data, "name", rows->cells[0][1]);
    cJSON_AddStringToObject(*data, "role", rows->cells[0][2]);
    cJSON_AddStringToObject(*data, "voice", rows->cells[0][3]);
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}
