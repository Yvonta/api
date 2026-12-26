#include "token.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "log.h"

static const char *pstr(cJSON *params, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item || !cJSON_IsString(item)) return NULL;
    return item->valuestring;
}

static long long pll(cJSON *params, const char *name, long long fallback)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item) return fallback;
    if (cJSON_IsNumber(item)) return (long long)item->valuedouble;
    if (cJSON_IsString(item)) return strtoll(item->valuestring, NULL, 10);
    return fallback;
}

static int fail(char *message, int message_size, int code, const char *text)
{
    snprintf(message, (size_t)message_size, "%s", text);
    return code;
}

TOKEN *TOKEN_CREATE(DATABASE *db, CONFIG *config, UTIL *util)
{
    TOKEN *v = (TOKEN *)calloc(1, sizeof(TOKEN));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    pthread_mutex_t *lock = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    pthread_mutex_init(lock, NULL);
    v->lock = lock;
    return v;
}

void TOKEN_DESTROY(TOKEN *v)
{
    if (!v) return;
    if (v->lock)
    {
        pthread_mutex_destroy((pthread_mutex_t *)v->lock);
        free(v->lock);
    }
    free(v);
}

int TOKEN_RESOLVEAPITOKEN(TOKEN *v, const char *apitoken, TOKENAUTH *auth)
{
    if (!apitoken || !*apitoken) return -1;
    char hash[65];
    UTIL_SHA256HEX(v->util, apitoken, hash);
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    const char *params[1] = {hash};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, userid, sandbox, ratelimitperminute FROM apitokens "
        "WHERE tokenhash = UNHEX(?) AND revokedat IS NULL "
        "AND (expiresat IS NULL OR expiresat > NOW())",
        1, params, NULL);
    int rc = -1;
    if (rows && rows->rows > 0)
    {
        auth->apitokenid = strtoll(rows->cells[0][0], NULL, 10);
        auth->maintainerid = strtoll(rows->cells[0][1], NULL, 10);
        auth->sandbox = atoi(rows->cells[0][2]);
        int perminute = atoi(rows->cells[0][3]);
        DATABASE_ROWSFREE(v->db, rows);
        if (!TOKEN_RATELIMIT(v, auth->apitokenid, perminute))
        {
            DATABASE_RELEASE(v->db, conn);
            return -2;
        }
        char idtext[32];
        snprintf(idtext, sizeof(idtext), "%lld", auth->apitokenid);
        const char *uparams[1] = {idtext};
        DATABASE_EXEC(v->db, conn,
            "UPDATE apitokens SET lastusedat = NOW() WHERE id = ?",
            1, uparams, NULL);
        rc = 0;
    }
    else if (rows)
    {
        DATABASE_ROWSFREE(v->db, rows);
    }
    DATABASE_RELEASE(v->db, conn);
    return rc;
}

int TOKEN_RATELIMIT(TOKEN *v, long long apitokenid, int perminute)
{
    if (perminute <= 0) return 1;
    long long window = (long long)time(NULL) / 60;
    pthread_mutex_lock((pthread_mutex_t *)v->lock);
    int slot = -1;
    int free_slot = -1;
    for (int i = 0; i < 64; i++)
    {
        if (v->ratetoken[i] == apitokenid && v->ratewindow[i] == window) slot = i;
        if (v->ratetoken[i] == 0 && free_slot < 0) free_slot = i;
    }
    if (slot < 0)
    {
        slot = free_slot >= 0 ? free_slot : (int)(apitokenid % 64);
        v->ratetoken[slot] = apitokenid;
        v->ratewindow[slot] = window;
        v->ratecount[slot] = 0;
    }
    v->ratecount[slot]++;
    int allowed = v->ratecount[slot] <= perminute;
    pthread_mutex_unlock((pthread_mutex_t *)v->lock);
    return allowed;
}

/* ------------------------------------------------------------------ */
/* Api-Token management (maintainer session, own tokens only)          */
/* ------------------------------------------------------------------ */

static int require_maintainer_session(TOKENAUTH *auth, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    if (strcmp(auth->sessiontype, "maintainer") != 0) return fail(message, message_size, 1403, "maintainer session required");
    if (auth->sessionuserid != auth->maintainerid) return fail(message, message_size, 1403, "session and Api-Token scope do not match");
    return 0;
}

int TOKEN_APITOKENCREATE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_maintainer_session(auth, message, message_size);
    if (check) return check;
    const char *appname = pstr(params, "appname");
    if (!appname) appname = "";
    int sandbox = pll(params, "sandbox", 0) ? 1 : 0;

    char token[65];
    if (UTIL_TOKENNEW(v->util, token) != 0) return fail(message, message_size, 1500, "random source failed");
    char hash[65];
    UTIL_SHA256HEX(v->util, token, hash);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char sandboxtext[8];
    char maintainertext[32];
    snprintf(sandboxtext, sizeof(sandboxtext), "%d", sandbox);
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    const char *iparams[4] = {maintainertext, appname, hash, sandboxtext};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO apitokens (userid, appname, tokenhash, sandbox) VALUES (?, ?, UNHEX(?), ?)",
        4, iparams, NULL);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not store Api-Token");
    }
    long long tokenid = DATABASE_LASTINSERT(v->db, conn);

    /* free sandbox test credits, once per maintainer (decided
     * 2026-12-14: free sandbox test credits for new maintainers) */
    long long granted = 0;
    if (sandbox && v->config->sandboxgrant > 0)
    {
        char count[32];
        const char *cparams[1] = {maintainertext};
        if (DATABASE_CELL(v->db, conn,
                "SELECT COUNT(*) FROM creditledger WHERE userid = ? AND kind = 'grant'",
                1, cparams, NULL, count, (int)sizeof(count)) == 0 && strtoll(count, NULL, 10) == 0)
        {
            char amount[32];
            snprintf(amount, sizeof(amount), "%lld", v->config->sandboxgrant);
            DATABASE_BEGIN(v->db, conn);
            DATABASE_EXEC(v->db, conn,
                "UPDATE users SET balancecredits = balancecredits + ? WHERE id = ? AND type = 'maintainer'",
                2, (const char *[]){amount, maintainertext}, NULL);
            char balance[32];
            DATABASE_CELL(v->db, conn, "SELECT balancecredits FROM users WHERE id = ?",
                          1, cparams, NULL, balance, (int)sizeof(balance));
            char tokenidtext[32];
            snprintf(tokenidtext, sizeof(tokenidtext), "%lld", tokenid);
            const char *lparams[5] = {maintainertext, amount, balance, tokenidtext, "sandbox test credits"};
            int isnull[5] = {0, 0, 0, 0, 0};
            if (DATABASE_EXEC(v->db, conn,
                    "INSERT INTO creditledger (userid, kind, credits, balanceafter, apitokenid, note) "
                    "VALUES (?, 'grant', ?, ?, ?, ?)",
                    5, lparams, isnull) == 0)
            {
                DATABASE_COMMIT(v->db, conn);
                granted = v->config->sandboxgrant;
            }
            else
            {
                DATABASE_ROLLBACK(v->db, conn);
            }
        }
    }

    char target[64];
    snprintf(target, sizeof(target), "apitokens:%lld", tokenid);
    DATABASE_AUDIT(v->db, conn, "audit", auth->maintainerid, tokenid, "tokencreate", NULL, target, NULL);
    DATABASE_RELEASE(v->db, conn);

    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "apitokenid", (double)tokenid);
    cJSON_AddStringToObject(*data, "apitoken", token);
    cJSON_AddStringToObject(*data, "appname", appname);
    cJSON_AddBoolToObject(*data, "sandbox", sandbox);
    if (granted > 0) cJSON_AddNumberToObject(*data, "sandboxgrant", (double)granted);
    return 0;
}

int TOKEN_APITOKENLIST(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    int check = require_maintainer_session(auth, message, message_size);
    if (check) return check;
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    const char *iparams[1] = {maintainertext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, appname, sandbox, ratelimitperminute, "
        "DATE_FORMAT(createdat, '%Y-%m-%d %H:%i:%s'), "
        "DATE_FORMAT(expiresat, '%Y-%m-%d %H:%i:%s'), "
        "DATE_FORMAT(revokedat, '%Y-%m-%d %H:%i:%s'), "
        "DATE_FORMAT(lastusedat, '%Y-%m-%d %H:%i:%s') "
        "FROM apitokens WHERE userid = ? ORDER BY id",
        1, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "apitokens");
    const char *names[8] = {"apitokenid", "appname", "sandbox", "ratelimitperminute",
                            "createdat", "expiresat", "revokedat", "lastusedat"};
    for (int r = 0; r < rows->rows; r++)
    {
        cJSON *row = cJSON_CreateObject();
        for (int c = 0; c < 8; c++)
        {
            const char *cell = rows->cells[r][c];
            if (!cell) cJSON_AddNullToObject(row, names[c]);
            else if (c == 0 || c == 2 || c == 3) cJSON_AddNumberToObject(row, names[c], strtod(cell, NULL));
            else cJSON_AddStringToObject(row, names[c], cell);
        }
        cJSON_AddItemToArray(list, row);
    }
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int TOKEN_APITOKENREVOKE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_maintainer_session(auth, message, message_size);
    if (check) return check;
    long long tokenid = pll(params, "apitokenid", 0);
    if (tokenid <= 0) return fail(message, message_size, 1001, "apitokenid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char tokenidtext[32];
    char maintainertext[32];
    snprintf(tokenidtext, sizeof(tokenidtext), "%lld", tokenid);
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    const char *iparams[2] = {tokenidtext, maintainertext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE apitokens SET revokedat = NOW() WHERE id = ? AND userid = ? AND revokedat IS NULL",
        2, iparams, NULL);
    long long affected = DATABASE_AFFECTED(v->db, conn);
    if (rc == 0 && affected > 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "apitokens:%lld", tokenid);
        DATABASE_AUDIT(v->db, conn, "audit", auth->maintainerid, tokenid, "tokenrevoke", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    if (affected == 0) return fail(message, message_size, 1404, "Api-Token not found or already revoked");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "apitokenid", (double)tokenid);
    cJSON_AddBoolToObject(*data, "revoked", 1);
    return 0;
}

/* ------------------------------------------------------------------ */
/* userid login tokens: issue / revoke                                 */
/* ------------------------------------------------------------------ */

/* May this session issue or revoke the login identity of the
 * target row? Maintainer of the presented token (the app
 * operator), the row itself, or the clone's owner. */
static int may_manage_identity(TOKEN *v, TOKENAUTH *auth, long long targetid,
                               char *typeout, int typeout_size, long long *ownerout)
{
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char targettext[32];
    snprintf(targettext, sizeof(targettext), "%lld", targetid);
    const char *iparams[1] = {targettext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT type, IFNULL(ownerid, 0), status FROM users WHERE id = ? AND deletedat IS NULL",
        1, iparams, NULL);
    int ok = 0;
    if (rows && rows->rows > 0)
    {
        snprintf(typeout, (size_t)typeout_size, "%s", rows->cells[0][0]);
        *ownerout = strtoll(rows->cells[0][1], NULL, 10);
        const char *status = rows->cells[0][2];
        if (strcmp(status, "active") == 0 &&
            (strcmp(typeout, "user") == 0 || strcmp(typeout, "clone") == 0))
        {
            if (strcmp(auth->sessiontype, "maintainer") == 0 && auth->sessionuserid == auth->maintainerid) ok = 1;
            else if (auth->sessionuserid == targetid) ok = 1;
            else if (strcmp(typeout, "clone") == 0 && auth->sessionuserid == *ownerout) ok = 1;
        }
    }
    if (rows) DATABASE_ROWSFREE(v->db, rows);
    DATABASE_RELEASE(v->db, conn);
    return ok;
}

int TOKEN_USERIDISSUE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    long long targetid = pll(params, "targetid", 0);
    if (targetid <= 0) return fail(message, message_size, 1001, "targetid required");
    char type[16] = "";
    long long ownerid = 0;
    if (!may_manage_identity(v, auth, targetid, type, (int)sizeof(type), &ownerid))
        return fail(message, message_size, 1403, "not allowed to issue a userid for this row");

    char token[65];
    if (UTIL_TOKENNEW(v->util, token) != 0) return fail(message, message_size, 1500, "random source failed");
    char hash[65];
    UTIL_SHA256HEX(v->util, token, hash);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char targettext[32];
    char apitokenidtext[32];
    snprintf(targettext, sizeof(targettext), "%lld", targetid);
    snprintf(apitokenidtext, sizeof(apitokenidtext), "%lld", auth->apitokenid);
    const char *iparams[3] = {hash, apitokenidtext, targettext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE users SET userhash = UNHEX(?), apitokenid = ?, "
        "userexpiresat = NULL, userrevokedat = NULL WHERE id = ?",
        3, iparams, NULL);
    if (rc == 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "users:%lld", targetid);
        DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "useridissue", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "could not store userid");

    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "targetid", (double)targetid);
    cJSON_AddStringToObject(*data, "type", type);
    cJSON_AddStringToObject(*data, "userid", token);
    return 0;
}

int TOKEN_USERIDREVOKE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    long long targetid = pll(params, "targetid", 0);
    if (targetid <= 0) return fail(message, message_size, 1001, "targetid required");
    char type[16] = "";
    long long ownerid = 0;
    if (!may_manage_identity(v, auth, targetid, type, (int)sizeof(type), &ownerid))
        return fail(message, message_size, 1403, "not allowed to revoke the userid of this row");

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char targettext[32];
    snprintf(targettext, sizeof(targettext), "%lld", targetid);
    const char *iparams[1] = {targettext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE users SET userrevokedat = NOW() WHERE id = ? AND userhash IS NOT NULL",
        1, iparams, NULL);
    long long affected = DATABASE_AFFECTED(v->db, conn);
    if (rc == 0 && affected > 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "users:%lld", targetid);
        DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "useridrevoke", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    if (affected == 0) return fail(message, message_size, 1404, "row has no userid to revoke");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "targetid", (double)targetid);
    cJSON_AddBoolToObject(*data, "revoked", 1);
    return 0;
}

/* ------------------------------------------------------------------ */
/* User resolve - the Axon hello path                                  */
/* ------------------------------------------------------------------ */

int TOKEN_USERRESOLVE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    const char *userid = pstr(params, "userid");
    if (!userid || strlen(userid) < 16) return fail(message, message_size, 1001, "userid required");

    char scopekey[160];
    snprintf(scopekey, sizeof(scopekey), "hello:%lld:%s", auth->apitokenid, auth->clientip);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);

    /* lockout: too many failed hellos from this token+ip lately */
    char fails[32];
    const char *fparams[1] = {scopekey};
    if (DATABASE_CELL(v->db, conn,
            "SELECT COUNT(*) FROM log WHERE kind = 'authfail' AND scopekey = ? "
            "AND createdat > NOW() - INTERVAL 15 MINUTE",
            1, fparams, NULL, fails, (int)sizeof(fails)) == 0 &&
        strtoll(fails, NULL, 10) >= 30)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1429, "too many failed attempts, try again later");
    }

    char hash[65];
    UTIL_SHA256HEX(v->util, userid, hash);
    char apitokenidtext[32];
    snprintf(apitokenidtext, sizeof(apitokenidtext), "%lld", auth->apitokenid);
    const char *iparams[2] = {apitokenidtext, hash};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT u.id, u.type, u.name, IFNULL(u.worldid, 0), IFNULL(u.ownerid, 0), "
        "t.userid, IFNULL(u.voiceid, ''), IFNULL(u.voicesampleref, ''), u.consentcloud "
        "FROM apitokens t JOIN users u ON u.apitokenid = t.id "
        "WHERE t.id = ? AND t.revokedat IS NULL "
        "AND (t.expiresat IS NULL OR t.expiresat > NOW()) "
        "AND u.userhash = UNHEX(?) "
        "AND u.type IN ('user','clone') "
        "AND u.status = 'active' AND u.deletedat IS NULL "
        "AND u.userrevokedat IS NULL "
        "AND (u.userexpiresat IS NULL OR u.userexpiresat > NOW())",
        2, iparams, NULL);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_AUDIT(v->db, conn, "authfail", -1, auth->apitokenid, "hello", scopekey, NULL, NULL);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "participant not found or not permitted");
    }

    long long id = strtoll(rows->cells[0][0], NULL, 10);
    const char *type = rows->cells[0][1];
    const char *name = rows->cells[0][2];
    long long worldid = strtoll(rows->cells[0][3], NULL, 10);
    long long maintainerid = strtoll(rows->cells[0][5], NULL, 10);
    char voiceid[129];
    char voicesampleref[513];
    char consentcloud[32];
    snprintf(voiceid, sizeof(voiceid), "%s", rows->cells[0][6]);
    snprintf(voicesampleref, sizeof(voicesampleref), "%s", rows->cells[0][7]);
    snprintf(consentcloud, sizeof(consentcloud), "%s", rows->cells[0][8]);
    char typecopy[16];
    char namecopy[129];
    snprintf(typecopy, sizeof(typecopy), "%s", type);
    snprintf(namecopy, sizeof(namecopy), "%s", name);
    DATABASE_ROWSFREE(v->db, rows);

    /* banned in its home world = no permission to enter */
    int canspeak = 0;
    int canmove = 0;
    long long mapversion = 0;
    char maphash[65] = "";
    char *geometry = NULL;
    if (worldid > 0)
    {
        char worldtext[32];
        char idtext[32];
        snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
        snprintf(idtext, sizeof(idtext), "%lld", id);
        const char *mparams[2] = {worldtext, idtext};
        char role[32] = "";
        int memberrc = DATABASE_CELL(v->db, conn,
            "SELECT role FROM worldmembers WHERE worldid = ? AND userid = ?",
            2, mparams, NULL, role, (int)sizeof(role));
        if (memberrc == 0 && strcmp(role, "banned") == 0)
        {
            DATABASE_AUDIT(v->db, conn, "authfail", id, auth->apitokenid, "hello", scopekey, NULL, NULL);
            DATABASE_RELEASE(v->db, conn);
            return fail(message, message_size, 1403, "participant is banned from its world");
        }
        canspeak = 1;
        canmove = 1;

        const char *vparams[1] = {worldtext};
        DATABASE_ROWS *vrows = DATABASE_SELECT(v->db, conn,
            "SELECT version, HEX(geometryhash), geometry FROM mapversions "
            "WHERE worldid = ? AND status = 'published' ORDER BY version DESC LIMIT 1",
            1, vparams, NULL);
        if (vrows && vrows->rows > 0)
        {
            mapversion = strtoll(vrows->cells[0][0], NULL, 10);
            snprintf(maphash, sizeof(maphash), "%s", vrows->cells[0][1] ? vrows->cells[0][1] : "");
            for (char *p = maphash; *p; p++)
            {
                if (*p >= 'A' && *p <= 'F') *p = (char)(*p - 'A' + 'a');
            }
            if (vrows->cells[0][2]) geometry = strdup(vrows->cells[0][2]);
        }
        if (vrows) DATABASE_ROWSFREE(v->db, vrows);
    }

    char idtext[32];
    snprintf(idtext, sizeof(idtext), "%lld", id);
    const char *uparams[1] = {idtext};
    DATABASE_EXEC(v->db, conn, "UPDATE users SET lastseenat = NOW() WHERE id = ?", 1, uparams, NULL);
    DATABASE_RELEASE(v->db, conn);

    /* connection-scoped sessionid: random, returned once, never
     * stored in `sessions` and never logged (decided 2026-12-14) */
    char sessionid[65];
    if (UTIL_TOKENNEW(v->util, sessionid) != 0)
    {
        free(geometry);
        return fail(message, message_size, 1500, "random source failed");
    }

    *data = cJSON_CreateObject();
    cJSON_AddStringToObject(*data, "sessionid", sessionid);
    cJSON_AddNumberToObject(*data, "id", (double)id);
    cJSON_AddStringToObject(*data, "type", typecopy);
    cJSON_AddStringToObject(*data, "name", namecopy);
    cJSON_AddNumberToObject(*data, "maintainerid", (double)maintainerid);
    if (worldid > 0)
    {
        cJSON_AddNumberToObject(*data, "worldid", (double)worldid);
        cJSON_AddNumberToObject(*data, "mapversion", (double)mapversion);
        cJSON_AddStringToObject(*data, "maphash", maphash);
    }
    else
    {
        cJSON_AddNullToObject(*data, "worldid");
        cJSON_AddNullToObject(*data, "mapversion");
        cJSON_AddNullToObject(*data, "maphash");
    }
    cJSON_AddBoolToObject(*data, "canspeak", canspeak);
    cJSON_AddBoolToObject(*data, "canmove", canmove);

    /* spawn from the published map, when there is one. A clone
     * first takes a spawn of kind "clone" whose key is his own
     * name (a place of his own in this world), then the plain
     * "clone" spawn, then "default". Anyone else gets "default",
     * exactly as before. A key that matches nothing falls back
     * silently, so a renamed clone never breaks his login
     * (spawn per clone, decided 2026-12-26). */
    cJSON *spawn = NULL;
    if (geometry)
    {
        cJSON *geo = cJSON_Parse(geometry);
        if (geo)
        {
            cJSON *spawns = cJSON_GetObjectItemCaseSensitive(geo, "spawns");
            int isclone = strcmp(typecopy, "clone") == 0;
            cJSON *keyed = NULL;
            cJSON *bykind = NULL;
            cJSON *fallback = NULL;
            cJSON *entry = NULL;
            cJSON_ArrayForEach(entry, spawns)
            {
                const char *kind = NULL;
                cJSON *kinditem = cJSON_GetObjectItemCaseSensitive(entry, "kind");
                if (kinditem && cJSON_IsString(kinditem)) kind = kinditem->valuestring;
                if (!kind) continue;
                if (isclone && strcmp(kind, "clone") == 0)
                {
                    if (!bykind) bykind = entry;
                    if (!keyed)
                    {
                        cJSON *keyitem = cJSON_GetObjectItemCaseSensitive(entry, "key");
                        if (keyitem && cJSON_IsString(keyitem) &&
                            strcmp(keyitem->valuestring, namecopy) == 0)
                            keyed = entry;
                    }
                }
                if (!fallback && strcmp(kind, "default") == 0) fallback = entry;
            }
            cJSON *chosen = keyed ? keyed : (bykind ? bykind : fallback);
            if (chosen)
            {
                spawn = cJSON_CreateObject();
                const char *axes[4] = {"x", "y", "z", "heading"};
                for (int i = 0; i < 4; i++)
                {
                    cJSON *axis = cJSON_GetObjectItemCaseSensitive(chosen, axes[i]);
                    cJSON_AddNumberToObject(spawn, axes[i],
                        axis && cJSON_IsNumber(axis) ? axis->valuedouble : 0.0);
                }
            }
            cJSON_Delete(geo);
        }
        free(geometry);
    }
    if (spawn) cJSON_AddItemToObject(*data, "spawn", spawn);
    else cJSON_AddNullToObject(*data, "spawn");

    if (strcmp(typecopy, "clone") == 0)
    {
        cJSON_AddStringToObject(*data, "voiceid", voiceid);
        cJSON_AddStringToObject(*data, "voicesampleref", voicesampleref);
        cJSON_AddStringToObject(*data, "consentcloud", consentcloud);
    }
    return 0;
}
