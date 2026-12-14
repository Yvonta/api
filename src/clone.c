#include "clone.h"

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

/* Serializes a JSON param (object/array) to compact text the
 * caller frees; NULL when the param is absent or not JSON. */
static char *pjson(cJSON *params, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item || cJSON_IsNull(item)) return NULL;
    if (cJSON_IsString(item)) return strdup(item->valuestring);
    return cJSON_PrintUnformatted(item);
}

CLONE *CLONE_CREATE(DATABASE *db, CONFIG *config, UTIL *util)
{
    CLONE *v = (CLONE *)calloc(1, sizeof(CLONE));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    return v;
}

void CLONE_DESTROY(CLONE *v)
{
    free(v);
}

/* The clone row as one cJSON object; JSON columns are embedded
 * as parsed JSON when they parse, else as plain strings. */
static cJSON *row_to_json(DATABASE_ROWS *rows, int r)
{
    const char *names[17] = {"id", "ownerid", "name", "roletext", "personavars",
                             "voiceid", "voicesampleref", "wombavatarid", "avatarurl",
                             "wearables", "consentcloud", "stewards", "schedule",
                             "resident", "worldid", "status", "createdat"};
    cJSON *row = cJSON_CreateObject();
    for (int c = 0; c < 17; c++)
    {
        const char *cell = rows->cells[r][c];
        const char *name = names[c];
        if (!cell)
        {
            cJSON_AddNullToObject(row, name);
        }
        else if (c == 0 || c == 1 || c == 13 || c == 14)
        {
            cJSON_AddNumberToObject(row, name, strtod(cell, NULL));
        }
        else if (c == 4 || c == 9 || c == 11 || c == 12)
        {
            cJSON *parsed = cJSON_Parse(cell);
            if (parsed) cJSON_AddItemToObject(row, name, parsed);
            else cJSON_AddStringToObject(row, name, cell);
        }
        else
        {
            cJSON_AddStringToObject(row, name, cell);
        }
    }
    return row;
}

#define CLONE_COLUMNS \
    "id, ownerid, name, roletext, personavars, voiceid, voicesampleref, " \
    "wombavatarid, avatarurl, wearables, consentcloud, stewards, schedule, " \
    "resident, IFNULL(worldid, 0), status, DATE_FORMAT(createdat, '%Y-%m-%d %H:%i:%s')"

static DATABASE_ROWS *fetch_clone(CLONE *v, MYSQL *conn, long long cloneid)
{
    char idtext[32];
    snprintf(idtext, sizeof(idtext), "%lld", cloneid);
    const char *params[1] = {idtext};
    return DATABASE_SELECT(v->db, conn,
        "SELECT " CLONE_COLUMNS " FROM users WHERE id = ? AND type = 'clone' AND deletedat IS NULL",
        1, params, NULL);
}

/* steward with "edit" permission in the clone's stewards JSON? */
static int steward_may_edit(const char *stewardsjson, long long userid)
{
    if (!stewardsjson) return 0;
    cJSON *list = cJSON_Parse(stewardsjson);
    if (!list) return 0;
    int ok = 0;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, list)
    {
        cJSON *uid = cJSON_GetObjectItemCaseSensitive(entry, "userid");
        cJSON *perm = cJSON_GetObjectItemCaseSensitive(entry, "permission");
        if (uid && cJSON_IsNumber(uid) && (long long)uid->valuedouble == userid &&
            perm && cJSON_IsString(perm) && strcmp(perm->valuestring, "edit") == 0) ok = 1;
    }
    cJSON_Delete(list);
    return ok;
}

int CLONE_CLONECREATE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    const char *name = pstr(params, "name");
    if (!name || !*name) return fail(message, message_size, 1001, "name required");
    const char *roletext = pstr(params, "roletext");
    const char *voiceid = pstr(params, "voiceid");
    const char *voicesampleref = pstr(params, "voicesampleref");
    const char *wombavatarid = pstr(params, "wombavatarid");
    const char *avatarurl = pstr(params, "avatarurl");
    const char *consentcloud = pstr(params, "consentcloud");
    if (!consentcloud) consentcloud = "ownhardwareonly";
    if (strcmp(consentcloud, "allow") != 0 && strcmp(consentcloud, "ownhardwareonly") != 0)
        return fail(message, message_size, 1001, "consentcloud must be allow or ownhardwareonly");
    char *personavars = pjson(params, "personavars");
    char *wearables = pjson(params, "wearables");
    char *stewards = pjson(params, "stewards");
    char *schedule = pjson(params, "schedule");
    long long resident = pll(params, "resident", 0) ? 1 : 0;
    long long worldid = pll(params, "worldid", 0);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char ownertext[32];
    snprintf(ownertext, sizeof(ownertext), "%lld", auth->sessionuserid);

    /* clone name unique per owner among living clones
     * (app-enforced, datamodel 3.1) */
    const char *cparams[2] = {ownertext, name};
    char count[32];
    if (DATABASE_CELL(v->db, conn,
            "SELECT COUNT(*) FROM users WHERE type = 'clone' AND ownerid = ? AND name = ? AND deletedat IS NULL",
            2, cparams, NULL, count, (int)sizeof(count)) == 0 && strtoll(count, NULL, 10) > 0)
    {
        DATABASE_RELEASE(v->db, conn);
        free(personavars); free(wearables); free(stewards); free(schedule);
        return fail(message, message_size, 1409, "a clone with this name already exists for this owner");
    }

    char residenttext[8];
    char worldtext[32];
    snprintf(residenttext, sizeof(residenttext), "%lld", resident);
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    const char *iparams[14] = {name, ownertext, roletext, personavars, voiceid,
                               voicesampleref, wombavatarid, avatarurl, wearables,
                               consentcloud, stewards, schedule, residenttext, worldtext};
    int isnull[14] = {0, 0, roletext ? 0 : 1, personavars ? 0 : 1, voiceid ? 0 : 1,
                      voicesampleref ? 0 : 1, wombavatarid ? 0 : 1, avatarurl ? 0 : 1,
                      wearables ? 0 : 1, 0, stewards ? 0 : 1, schedule ? 0 : 1, 0, worldid > 0 ? 0 : 1};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO users (type, name, ownerid, roletext, personavars, voiceid, "
        "voicesampleref, wombavatarid, avatarurl, wearables, consentcloud, stewards, "
        "schedule, resident, worldid) "
        "VALUES ('clone', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
        14, iparams, isnull);
    free(personavars); free(wearables); free(stewards); free(schedule);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not create clone");
    }
    long long cloneid = DATABASE_LASTINSERT(v->db, conn);
    char target[64];
    snprintf(target, sizeof(target), "users:%lld", cloneid);
    DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "clonecreate", NULL, target, NULL);
    DATABASE_ROWS *rows = fetch_clone(v, conn, cloneid);
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1500, "clone created but not readable");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "clone", row_to_json(rows, 0));
    DATABASE_ROWSFREE(v->db, rows);
    E("clone: created users.id=%lld owner=%lld", cloneid, auth->sessionuserid);
    return 0;
}

int CLONE_CLONEUPDATE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    long long cloneid = pll(params, "cloneid", 0);
    if (cloneid <= 0) return fail(message, message_size, 1001, "cloneid required");

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    DATABASE_ROWS *rows = fetch_clone(v, conn, cloneid);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1404, "clone not found");
    }
    long long ownerid = strtoll(rows->cells[0][1], NULL, 10);
    const char *oldconsent = rows->cells[0][10];
    char oldconsentcopy[32];
    snprintf(oldconsentcopy, sizeof(oldconsentcopy), "%s", oldconsent ? oldconsent : "");
    /* stewards JSON is column 11 in CLONE_COLUMNS order */
    int allowed = auth->sessionuserid == ownerid ||
                  steward_may_edit(rows->cells[0][11], auth->sessionuserid);
    if (!allowed)
    {
        DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "only the owner or an edit steward may change this clone");
    }

    /* merge: start from the stored row, override what was sent */
    const char *name = pstr(params, "name");
    const char *roletext = pstr(params, "roletext");
    const char *voiceid = pstr(params, "voiceid");
    const char *voicesampleref = pstr(params, "voicesampleref");
    const char *wombavatarid = pstr(params, "wombavatarid");
    const char *avatarurl = pstr(params, "avatarurl");
    const char *consentcloud = pstr(params, "consentcloud");
    char *personavars = pjson(params, "personavars");
    char *wearables = pjson(params, "wearables");
    char *stewards = pjson(params, "stewards");
    char *schedule = pjson(params, "schedule");
    if (!name) name = rows->cells[0][2];
    if (!roletext) roletext = rows->cells[0][3];
    if (!personavars) personavars = rows->cells[0][4] ? strdup(rows->cells[0][4]) : NULL;
    if (!voiceid) voiceid = rows->cells[0][5];
    if (!voicesampleref) voicesampleref = rows->cells[0][6];
    if (!wombavatarid) wombavatarid = rows->cells[0][7];
    if (!avatarurl) avatarurl = rows->cells[0][8];
    if (!wearables) wearables = rows->cells[0][9] ? strdup(rows->cells[0][9]) : NULL;
    if (!consentcloud) consentcloud = oldconsentcopy;
    if (strcmp(consentcloud, "allow") != 0 && strcmp(consentcloud, "ownhardwareonly") != 0)
    {
        DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        free(personavars); free(wearables); free(stewards); free(schedule);
        return fail(message, message_size, 1001, "consentcloud must be allow or ownhardwareonly");
    }
    if (!stewards) stewards = rows->cells[0][11] ? strdup(rows->cells[0][11]) : NULL;
    if (!schedule) schedule = rows->cells[0][12] ? strdup(rows->cells[0][12]) : NULL;
    long long resident = cJSON_GetObjectItemCaseSensitive(params, "resident")
        ? (pll(params, "resident", 0) ? 1 : 0) : strtoll(rows->cells[0][13], NULL, 10);
    long long worldid = cJSON_GetObjectItemCaseSensitive(params, "worldid")
        ? pll(params, "worldid", 0) : strtoll(rows->cells[0][14], NULL, 10);

    char cloneidtext[32];
    char residenttext[8];
    char worldtext[32];
    snprintf(cloneidtext, sizeof(cloneidtext), "%lld", cloneid);
    snprintf(residenttext, sizeof(residenttext), "%lld", resident);
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    const char *iparams[14] = {name, roletext, personavars, voiceid, voicesampleref,
                               wombavatarid, avatarurl, wearables, consentcloud,
                               stewards, schedule, residenttext, worldtext, cloneidtext};
    int isnull[14] = {0, roletext ? 0 : 1, personavars ? 0 : 1, voiceid ? 0 : 1,
                      voicesampleref ? 0 : 1, wombavatarid ? 0 : 1, avatarurl ? 0 : 1,
                      wearables ? 0 : 1, 0, stewards ? 0 : 1, schedule ? 0 : 1,
                      0, worldid > 0 ? 0 : 1, 0};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE users SET name = ?, roletext = ?, personavars = ?, voiceid = ?, "
        "voicesampleref = ?, wombavatarid = ?, avatarurl = ?, wearables = ?, "
        "consentcloud = ?, stewards = ?, schedule = ?, resident = ?, worldid = ? "
        "WHERE id = ? AND type = 'clone'",
        14, iparams, isnull);
    free(personavars); free(wearables); free(stewards); free(schedule);
    DATABASE_ROWSFREE(v->db, rows);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not update clone");
    }
    char target[64];
    snprintf(target, sizeof(target), "users:%lld", cloneid);
    DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "cloneupdate", NULL, target, NULL);
    if (strcmp(consentcloud, oldconsentcopy) != 0)
        DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "consentchange", NULL, target, NULL);
    DATABASE_ROWS *fresh = fetch_clone(v, conn, cloneid);
    DATABASE_RELEASE(v->db, conn);
    if (!fresh || fresh->rows == 0)
    {
        if (fresh) DATABASE_ROWSFREE(v->db, fresh);
        return fail(message, message_size, 1500, "clone updated but not readable");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "clone", row_to_json(fresh, 0));
    DATABASE_ROWSFREE(v->db, fresh);
    return 0;
}

int CLONE_CLONELIST(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    (void)params;
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char ownertext[32];
    snprintf(ownertext, sizeof(ownertext), "%lld", auth->sessionuserid);
    const char *iparams[1] = {ownertext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT " CLONE_COLUMNS " FROM users WHERE type = 'clone' AND ownerid = ? AND deletedat IS NULL ORDER BY id",
        1, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "clones");
    for (int r = 0; r < rows->rows; r++) cJSON_AddItemToArray(list, row_to_json(rows, r));
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int CLONE_CLONEGET(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    DATABASE_ROWS *rows = NULL;

    const char *userid = pstr(params, "userid");
    long long cloneid = pll(params, "cloneid", 0);
    if (userid)
    {
        /* Brains path: the clone's own login token, scoped by
         * the presented Api-Token (design 5 item 1) */
        char hash[65];
        UTIL_SHA256HEX(v->util, userid, hash);
        char apitokenidtext[32];
        snprintf(apitokenidtext, sizeof(apitokenidtext), "%lld", auth->apitokenid);
        const char *iparams[2] = {apitokenidtext, hash};
        rows = DATABASE_SELECT(v->db, conn,
            "SELECT " CLONE_COLUMNS " FROM users "
            "WHERE type = 'clone' AND apitokenid = ? AND userhash = UNHEX(?) "
            "AND status = 'active' AND deletedat IS NULL AND userrevokedat IS NULL "
            "AND (userexpiresat IS NULL OR userexpiresat > NOW())",
            2, iparams, NULL);
    }
    else if (cloneid > 0 && auth->sessionuserid > 0)
    {
        /* owner path: the session user fetching their own clone */
        rows = fetch_clone(v, conn, cloneid);
        if (rows && rows->rows > 0 && strtoll(rows->cells[0][1], NULL, 10) != auth->sessionuserid)
        {
            DATABASE_ROWSFREE(v->db, rows);
            rows = NULL;
        }
    }
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1404, "clone not found");
    }
    *data = cJSON_CreateObject();
    cJSON_AddItemToObject(*data, "clone", row_to_json(rows, 0));
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int CLONE_CLONEDELETE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    long long cloneid = pll(params, "cloneid", 0);
    if (cloneid <= 0) return fail(message, message_size, 1001, "cloneid required");
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char cloneidtext[32];
    char ownertext[32];
    snprintf(cloneidtext, sizeof(cloneidtext), "%lld", cloneid);
    snprintf(ownertext, sizeof(ownertext), "%lld", auth->sessionuserid);
    const char *iparams[2] = {cloneidtext, ownertext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE users SET deletedat = NOW() WHERE id = ? AND type = 'clone' AND ownerid = ? AND deletedat IS NULL",
        2, iparams, NULL);
    long long affected = DATABASE_AFFECTED(v->db, conn);
    if (rc == 0 && affected > 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "users:%lld", cloneid);
        DATABASE_AUDIT(v->db, conn, "audit", auth->sessionuserid, auth->apitokenid, "clonedelete", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (rc != 0) return fail(message, message_size, 1500, "database error");
    if (affected == 0) return fail(message, message_size, 1404, "clone not found for this owner");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "cloneid", (double)cloneid);
    cJSON_AddBoolToObject(*data, "deleted", 1);
    return 0;
}
