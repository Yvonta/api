#include "world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static char *pjson(cJSON *params, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item || cJSON_IsNull(item)) return NULL;
    if (cJSON_IsString(item)) return strdup(item->valuestring);
    return cJSON_PrintUnformatted(item);
}

WORLD *WORLD_CREATE(DATABASE *db, CONFIG *config, UTIL *util)
{
    WORLD *v = (WORLD *)calloc(1, sizeof(WORLD));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    return v;
}

void WORLD_DESTROY(WORLD *v)
{
    free(v);
}

int WORLD_ACCESSROLE(WORLD *v, MYSQL *conn, long long worldid, long long userid,
                     char *out, int out_size)
{
    char worldtext[32];
    char usertext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(usertext, sizeof(usertext), "%lld", userid);
    const char *params[2] = {worldtext, usertext};
    char owner[32];
    if (DATABASE_CELL(v->db, conn,
            "SELECT ownerid FROM worlds WHERE id = ? AND deletedat IS NULL",
            1, params, NULL, owner, (int)sizeof(owner)) != 0) return 0;
    if (userid > 0 && strtoll(owner, NULL, 10) == userid)
    {
        snprintf(out, (size_t)out_size, "owner");
        return 1;
    }
    char role[32];
    if (userid > 0 && DATABASE_CELL(v->db, conn,
            "SELECT role FROM worldmembers WHERE worldid = ? AND userid = ?",
            2, params, NULL, role, (int)sizeof(role)) == 0)
    {
        if (strcmp(role, "banned") == 0) return 0;
        snprintf(out, (size_t)out_size, "%s", role);
        return 1;
    }
    char ispublic[8];
    if (DATABASE_CELL(v->db, conn,
            "SELECT public FROM worlds WHERE id = ? AND deletedat IS NULL",
            1, params, NULL, ispublic, (int)sizeof(ispublic)) == 0 && atoi(ispublic) == 1)
    {
        snprintf(out, (size_t)out_size, "public");
        return 1;
    }
    return 0;
}

int WORLD_CANEDIT(WORLD *v, MYSQL *conn, long long worldid, long long userid)
{
    char role[32] = "";
    if (!WORLD_ACCESSROLE(v, conn, worldid, userid, role, (int)sizeof(role))) return 0;
    return strcmp(role, "owner") == 0 || strcmp(role, "editor") == 0;
}

#define WORLD_COLUMNS \
    "id, ownerid, name, IFNULL(description, ''), rules, " \
    "IFNULL(renderassetref, ''), public, " \
    "DATE_FORMAT(createdat, '%Y-%m-%d %H:%i:%s'), DATE_FORMAT(updatedat, '%Y-%m-%d %H:%i:%s')"

static cJSON *world_row_to_json(DATABASE_ROWS *rows, int r)
{
    const char *names[9] = {"id", "ownerid", "name", "description", "rules",
                            "renderassetref", "public", "createdat", "updatedat"};
    cJSON *row = cJSON_CreateObject();
    for (int c = 0; c < 9; c++)
    {
        const char *cell = rows->cells[r][c];
        if (!cell) cJSON_AddNullToObject(row, names[c]);
        else if (c == 0 || c == 1 || c == 6) cJSON_AddNumberToObject(row, names[c], strtod(cell, NULL));
        else if (c == 4)
        {
            cJSON *parsed = cJSON_Parse(cell);
            if (parsed) cJSON_AddItemToObject(row, names[c], parsed);
            else cJSON_AddStringToObject(row, names[c], cell);
        }
        else cJSON_AddStringToObject(row, names[c], cell);
    }
    return row;
}

static DATABASE_ROWS *fetch_world(WORLD *v, MYSQL *conn, long long worldid)
{
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    const char *params[1] = {worldtext};
    return DATABASE_SELECT(v->db, conn,
        "SELECT " WORLD_COLUMNS " FROM worlds WHERE id = ? AND deletedat IS NULL",
        1, params, NULL);
}

static int require_session(TOKENAUTH *auth, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    return 0;
}

int WORLD_WORLDCREATE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_session(auth, message, message_size);
    if (check) return check;
    const char *name = pstr(params, "name");
    if (!name || !*name) return fail(message, message_size, 1001, "name required");
    const char *description = pstr(params, "description");
    const char *renderassetref = pstr(params, "renderassetref");
    char *rules = pjson(params, "rules");
    long long ispublic = pll(params, "public", 0) ? 1 : 0;

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char ownertext[32];
    char publictext[8];
    snprintf(ownertext, sizeof(ownertext), "%lld", auth->sessionuserid);
    snprintf(publictext, sizeof(publictext), "%lld", ispublic);
    const char *iparams[6] = {ownertext, name, description, rules, renderassetref, publictext};
    int isnull[6] = {0, 0, description ? 0 : 1, rules ? 0 : 1, renderassetref ? 0 : 1, 0};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO worlds (ownerid, name, description, rules, renderassetref, public) "
        "VALUES (?, ?, ?, ?, ?, ?)",
        6, iparams, isnull);
    free(rules);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not create world");
    }
    long long worldid = DATABASE_LASTINSERT(v->db, conn);
    char target[64];
    snprintf(target, sizeof(target), "worlds:%lld", worldid);
    DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "worldcreate", NULL, target, NULL);
    DATABASE_ROWS *rows = fetch_world(v, conn, worldid);
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1500, "world created but not readable");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "world", world_row_to_json(rows, 0));
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int WORLD_WORLDUPDATE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_session(auth, message, message_size);
    if (check) return check;
    long long worldid = pll(params, "worldid", 0);
    if (worldid <= 0) return fail(message, message_size, 1001, "worldid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    if (!WORLD_CANEDIT(v, conn, worldid, auth->sessionuserid))
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "only the owner or an editor may change this world");
    }
    DATABASE_ROWS *rows = fetch_world(v, conn, worldid);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1404, "world not found");
    }
    const char *name = pstr(params, "name");
    const char *description = pstr(params, "description");
    const char *renderassetref = pstr(params, "renderassetref");
    char *rules = pjson(params, "rules");
    if (!name) name = rows->cells[0][2];
    if (!description) description = rows->cells[0][3];
    if (!rules) rules = rows->cells[0][4] ? strdup(rows->cells[0][4]) : NULL;
    if (!renderassetref) renderassetref = rows->cells[0][5];
    long long ispublic = cJSON_GetObjectItemCaseSensitive(params, "public")
        ? (pll(params, "public", 0) ? 1 : 0) : strtoll(rows->cells[0][6], NULL, 10);
    char worldtext[32];
    char publictext[8];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(publictext, sizeof(publictext), "%lld", ispublic);
    const char *iparams[6] = {name, description, rules, renderassetref, publictext, worldtext};
    int isnull[6] = {0, description ? 0 : 1, rules ? 0 : 1, renderassetref ? 0 : 1, 0, 0};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE worlds SET name = ?, description = ?, rules = ?, renderassetref = ?, public = ? WHERE id = ?",
        6, iparams, isnull);
    free(rules);
    DATABASE_ROWSFREE(v->db, rows);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not update world");
    }
    DATABASE_ROWS *fresh = fetch_world(v, conn, worldid);
    DATABASE_RELEASE(v->db, conn);
    if (!fresh || fresh->rows == 0)
    {
        if (fresh) DATABASE_ROWSFREE(v->db, fresh);
        return fail(message, message_size, 1500, "world updated but not readable");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "world", world_row_to_json(fresh, 0));
    DATABASE_ROWSFREE(v->db, fresh);
    return 0;
}

int WORLD_WORLDGET(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    long long worldid = pll(params, "worldid", 0);
    if (worldid <= 0) return fail(message, message_size, 1001, "worldid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char role[32] = "";
    if (!WORLD_ACCESSROLE(v, conn, worldid, auth->sessionuserid, role, (int)sizeof(role)))
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "no access to this world");
    }
    DATABASE_ROWS *rows = fetch_world(v, conn, worldid);
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1404, "world not found");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "world", world_row_to_json(rows, 0));
    cJSON_AddStringToObject(*data, "accessrole", role);
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int WORLD_WORLDLIST(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    int check = require_session(auth, message, message_size);
    if (check) return check;
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char usertext[32];
    snprintf(usertext, sizeof(usertext), "%lld", auth->sessionuserid);
    const char *iparams[2] = {usertext, usertext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT " WORLD_COLUMNS " FROM worlds w WHERE w.deletedat IS NULL AND "
        "(w.ownerid = ? OR EXISTS (SELECT 1 FROM worldmembers m WHERE m.worldid = w.id AND m.userid = ? AND m.role != 'banned')) "
        "ORDER BY w.id",
        2, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "worlds");
    for (int r = 0; r < rows->rows; r++) cJSON_AddItemToArray(list, world_row_to_json(rows, r));
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int WORLD_WORLDDELETE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_session(auth, message, message_size);
    if (check) return check;
    long long worldid = pll(params, "worldid", 0);
    if (worldid <= 0) return fail(message, message_size, 1001, "worldid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    char ownertext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(ownertext, sizeof(ownertext), "%lld", auth->sessionuserid);
    const char *iparams[2] = {worldtext, ownertext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE worlds SET deletedat = NOW() WHERE id = ? AND ownerid = ? AND deletedat IS NULL",
        2, iparams, NULL);
    long long affected = DATABASE_AFFECTED(v->db, conn);
    if (rc == 0 && affected > 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "worlds:%lld", worldid);
        DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "worlddelete", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    if (affected == 0) return fail(message, message_size, 1404, "world not found for this owner");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "worldid", (double)worldid);
    cJSON_AddBoolToObject(*data, "deleted", 1);
    return 0;
}

int WORLD_WORLDMEMBERADD(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_session(auth, message, message_size);
    if (check) return check;
    long long worldid = pll(params, "worldid", 0);
    long long userid = pll(params, "userid", 0);
    const char *role = pstr(params, "role");
    if (!role) role = "member";
    if (worldid <= 0 || userid <= 0) return fail(message, message_size, 1001, "worldid and userid required");
    if (strcmp(role, "editor") != 0 && strcmp(role, "member") != 0 &&
        strcmp(role, "visitor") != 0 && strcmp(role, "banned") != 0)
        return fail(message, message_size, 1001, "role must be editor, member, visitor or banned");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    if (!WORLD_CANEDIT(v, conn, worldid, auth->sessionuserid))
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "only the owner or an editor may change members");
    }
    char worldtext[32];
    char usertext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(usertext, sizeof(usertext), "%lld", userid);
    const char *iparams[3] = {worldtext, usertext, role};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO worldmembers (worldid, userid, role) VALUES (?, ?, ?) "
        "ON DUPLICATE KEY UPDATE role = VALUES(role)",
        3, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "could not add member (user must exist)");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "worldid", (double)worldid);
    cJSON_AddNumberToObject(*data, "userid", (double)userid);
    cJSON_AddStringToObject(*data, "role", role);
    return 0;
}

int WORLD_WORLDMEMBERREMOVE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_session(auth, message, message_size);
    if (check) return check;
    long long worldid = pll(params, "worldid", 0);
    long long userid = pll(params, "userid", 0);
    if (worldid <= 0 || userid <= 0) return fail(message, message_size, 1001, "worldid and userid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    if (!WORLD_CANEDIT(v, conn, worldid, auth->sessionuserid))
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "only the owner or an editor may change members");
    }
    char worldtext[32];
    char usertext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(usertext, sizeof(usertext), "%lld", userid);
    const char *iparams[2] = {worldtext, usertext};
    int rc = DATABASE_EXEC(v->db, conn,
        "DELETE FROM worldmembers WHERE worldid = ? AND userid = ?",
        2, iparams, NULL);
    long long affected = DATABASE_AFFECTED(v->db, conn);
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    if (affected == 0) return fail(message, message_size, 1404, "member not found");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "worldid", (double)worldid);
    cJSON_AddNumberToObject(*data, "userid", (double)userid);
    cJSON_AddBoolToObject(*data, "removed", 1);
    return 0;
}

int WORLD_WORLDMEMBERLIST(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    long long worldid = pll(params, "worldid", 0);
    if (worldid <= 0) return fail(message, message_size, 1001, "worldid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char role[32] = "";
    if (!WORLD_ACCESSROLE(v, conn, worldid, auth->sessionuserid, role, (int)sizeof(role)))
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "no access to this world");
    }
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    const char *iparams[1] = {worldtext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT m.userid, u.type, u.name, m.role FROM worldmembers m "
        "JOIN users u ON u.id = m.userid WHERE m.worldid = ? ORDER BY m.userid",
        1, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "members");
    const char *names[4] = {"userid", "type", "name", "role"};
    for (int r = 0; r < rows->rows; r++)
    {
        cJSON *row = cJSON_CreateObject();
        for (int c = 0; c < 4; c++)
        {
            const char *cell = rows->cells[r][c];
            if (!cell) cJSON_AddNullToObject(row, names[c]);
            else if (c == 0) cJSON_AddNumberToObject(row, names[c], strtod(cell, NULL));
            else cJSON_AddStringToObject(row, names[c], cell);
        }
        cJSON_AddItemToArray(list, row);
    }
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}
