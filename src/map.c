#include "map.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "log.h"

/* ------------------------------------------------------------------ */
/* growable text buffer + canonical JSON                               */
/* ------------------------------------------------------------------ */

typedef struct {
    char *text;
    size_t length;
    size_t capacity;
} TEXTBUF;

static void buf_add(TEXTBUF *buf, const char *text)
{
    size_t add = strlen(text);
    if (buf->length + add + 1 > buf->capacity)
    {
        size_t capacity = buf->capacity ? buf->capacity : 256;
        while (buf->length + add + 1 > capacity) capacity *= 2;
        buf->text = (char *)realloc(buf->text, capacity);
        buf->capacity = capacity;
    }
    memcpy(buf->text + buf->length, text, add + 1);
    buf->length += add;
}

static void buf_add_escaped(TEXTBUF *buf, const char *text)
{
    buf_add(buf, "\"");
    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
    {
        char tmp[8];
        switch (*p)
        {
            case '"': buf_add(buf, "\\\""); break;
            case '\\': buf_add(buf, "\\\\"); break;
            case '\n': buf_add(buf, "\\n"); break;
            case '\r': buf_add(buf, "\\r"); break;
            case '\t': buf_add(buf, "\\t"); break;
            default:
                if (*p < 0x20)
                {
                    snprintf(tmp, sizeof(tmp), "\\u%04x", *p);
                    buf_add(buf, tmp);
                }
                else
                {
                    tmp[0] = (char)*p;
                    tmp[1] = '\0';
                    buf_add(buf, tmp);
                }
        }
    }
    buf_add(buf, "\"");
}

static int key_compare(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Canonical form: object keys sorted, arrays in order, numbers
 * with fixed formatting - the same document always produces the
 * same bytes, so the SHA-256 over it is a stable ETag. */
static void canonical_write(TEXTBUF *buf, cJSON *item)
{
    if (!item)
    {
        buf_add(buf, "null");
        return;
    }
    if (cJSON_IsNull(item)) buf_add(buf, "null");
    else if (cJSON_IsBool(item)) buf_add(buf, cJSON_IsTrue(item) ? "true" : "false");
    else if (cJSON_IsNumber(item))
    {
        char number[40];
        double value = item->valuedouble;
        if (value == (double)(long long)value && fabs(value) < 9.0e15)
            snprintf(number, sizeof(number), "%lld", (long long)value);
        else
            snprintf(number, sizeof(number), "%.10g", value);
        buf_add(buf, number);
    }
    else if (cJSON_IsString(item)) buf_add_escaped(buf, item->valuestring ? item->valuestring : "");
    else if (cJSON_IsArray(item))
    {
        buf_add(buf, "[");
        int first = 1;
        cJSON *child = NULL;
        cJSON_ArrayForEach(child, item)
        {
            if (!first) buf_add(buf, ",");
            first = 0;
            canonical_write(buf, child);
        }
        buf_add(buf, "]");
    }
    else if (cJSON_IsObject(item))
    {
        int count = 0;
        cJSON *child = NULL;
        cJSON_ArrayForEach(child, item) count++;
        const char **keys = (const char **)malloc(sizeof(const char *) * (size_t)(count > 0 ? count : 1));
        int i = 0;
        cJSON_ArrayForEach(child, item) keys[i++] = child->string;
        qsort(keys, (size_t)count, sizeof(const char *), key_compare);
        buf_add(buf, "{");
        for (int k = 0; k < count; k++)
        {
            if (k > 0) buf_add(buf, ",");
            buf_add_escaped(buf, keys[k]);
            buf_add(buf, ":");
            canonical_write(buf, cJSON_GetObjectItemCaseSensitive(item, keys[k]));
        }
        buf_add(buf, "}");
        free(keys);
    }
}

static char *canonicalize(cJSON *item)
{
    TEXTBUF buf = {NULL, 0, 0};
    canonical_write(&buf, item);
    if (!buf.text) buf.text = strdup("");
    return buf.text;
}

/* ------------------------------------------------------------------ */
/* validation                                                          */
/* ------------------------------------------------------------------ */

static void add_error(cJSON *errors, const char *path, const char *code, const char *text)
{
    cJSON *error = cJSON_CreateObject();
    cJSON_AddStringToObject(error, "path", path);
    cJSON_AddStringToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", text);
    cJSON_AddItemToArray(errors, error);
}

static int is_number(cJSON *item)
{
    return item && cJSON_IsNumber(item) && isfinite(item->valuedouble);
}

static int vec_ok(cJSON *item, int count)
{
    if (!item || !cJSON_IsArray(item) || cJSON_GetArraySize(item) != count) return 0;
    for (int i = 0; i < count; i++)
    {
        if (!is_number(cJSON_GetArrayItem(item, i))) return 0;
    }
    return 1;
}

static double vec_at(cJSON *item, int index)
{
    cJSON *part = cJSON_GetArrayItem(item, index);
    return part ? part->valuedouble : 0.0;
}

static const char *key_of(cJSON *item)
{
    cJSON *key = cJSON_GetObjectItemCaseSensitive(item, "key");
    if (!key || !cJSON_IsString(key)) return NULL;
    return key->valuestring;
}

static int key_exists(cJSON *array, const char *wanted)
{
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, array)
    {
        const char *key = key_of(entry);
        if (key && strcmp(key, wanted) == 0) return 1;
    }
    return 0;
}

static void check_unique_keys(cJSON *errors, cJSON *array, const char *path)
{
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, array)
    {
        const char *key = key_of(entry);
        if (!key)
        {
            add_error(errors, path, "missingkey", "every entry needs a string key");
            continue;
        }
        cJSON *other = NULL;
        int seen = 0;
        cJSON_ArrayForEach(other, array)
        {
            const char *otherkey = key_of(other);
            if (otherkey && strcmp(otherkey, key) == 0) seen++;
        }
        if (seen > 1)
        {
            char detail[160];
            snprintf(detail, sizeof(detail), "duplicate key %s", key);
            add_error(errors, path, "duplicatekey", detail);
            return;
        }
    }
}

static int segments_cross(double ax, double az, double bx, double bz,
                          double cx, double cz, double dx, double dz)
{
    double d1 = (dx - cx) * (az - cz) - (dz - cz) * (ax - cx);
    double d2 = (dx - cx) * (bz - cz) - (dz - cz) * (bx - cx);
    double d3 = (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
    double d4 = (bx - ax) * (dz - az) - (bz - az) * (dx - ax);
    return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) &&
           ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}

/* Full structural validation; publish adds the inside-bounds and
 * default-spawn rules. Returns the number of errors found. */
static int validate_geometry(cJSON *geo, int publish, cJSON *errors)
{
    if (!geo || !cJSON_IsObject(geo))
    {
        add_error(errors, "", "notanobject", "geometry must be a JSON object");
        return 1;
    }
    cJSON *bounds = cJSON_GetObjectItemCaseSensitive(geo, "bounds");
    double bmin[3] = {0, 0, 0};
    double bmax[3] = {0, 0, 0};
    int boundsset = 0;
    if (!bounds)
    {
        add_error(errors, "bounds", "missing", "bounds is required");
    }
    else
    {
        cJSON *mn = cJSON_GetObjectItemCaseSensitive(bounds, "min");
        cJSON *mx = cJSON_GetObjectItemCaseSensitive(bounds, "max");
        if (!vec_ok(mn, 3) || !vec_ok(mx, 3))
        {
            add_error(errors, "bounds", "badbounds", "bounds.min and bounds.max are [x,y,z] numbers");
        }
        else
        {
            for (int i = 0; i < 3; i++)
            {
                bmin[i] = vec_at(mn, i);
                bmax[i] = vec_at(mx, i);
                if (bmin[i] >= bmax[i]) add_error(errors, "bounds", "badbounds", "bounds.min must be below bounds.max");
            }
            boundsset = 1;
        }
    }

    cJSON *floors = cJSON_GetObjectItemCaseSensitive(geo, "floors");
    if (floors && !cJSON_IsArray(floors)) add_error(errors, "floors", "notanarray", "floors must be an array");
    if (floors) check_unique_keys(errors, floors, "floors");

    cJSON *rooms = cJSON_GetObjectItemCaseSensitive(geo, "rooms");
    if (rooms && !cJSON_IsArray(rooms)) add_error(errors, "rooms", "notanarray", "rooms must be an array");
    if (rooms && cJSON_GetArraySize(rooms) > 512) add_error(errors, "rooms", "toomany", "at most 512 rooms");
    if (rooms)
    {
        check_unique_keys(errors, rooms, "rooms");
        cJSON *room = NULL;
        cJSON_ArrayForEach(room, rooms)
        {
            const char *shapeitem = NULL;
            cJSON *shape = cJSON_GetObjectItemCaseSensitive(room, "shape");
            if (shape && cJSON_IsString(shape)) shapeitem = shape->valuestring;
            if (!shapeitem || (strcmp(shapeitem, "box") != 0 && strcmp(shapeitem, "circle") != 0 && strcmp(shapeitem, "polygon") != 0))
            {
                add_error(errors, "rooms", "badshape", "room shape must be box, circle or polygon");
                continue;
            }
            if (strcmp(shapeitem, "box") == 0)
            {
                cJSON *mn = cJSON_GetObjectItemCaseSensitive(room, "min");
                cJSON *mx = cJSON_GetObjectItemCaseSensitive(room, "max");
                if (!vec_ok(mn, 3) || !vec_ok(mx, 3))
                {
                    add_error(errors, "rooms", "badbox", "box room needs min and max [x,y,z]");
                }
                else if (publish && boundsset)
                {
                    for (int i = 0; i < 3; i++)
                    {
                        if (vec_at(mn, i) < bmin[i] || vec_at(mx, i) > bmax[i])
                            add_error(errors, "rooms", "outsidebounds", "room lies outside bounds");
                    }
                }
            }
            else if (strcmp(shapeitem, "circle") == 0)
            {
                cJSON *center = cJSON_GetObjectItemCaseSensitive(room, "center");
                cJSON *radius = cJSON_GetObjectItemCaseSensitive(room, "radius");
                if (!vec_ok(center, 3) || !is_number(radius) || radius->valuedouble <= 0)
                    add_error(errors, "rooms", "badcircle", "circle room needs center [x,y,z] and radius > 0");
                else if (publish && boundsset &&
                         (vec_at(center, 0) < bmin[0] || vec_at(center, 0) > bmax[0] ||
                          vec_at(center, 2) < bmin[2] || vec_at(center, 2) > bmax[2]))
                    add_error(errors, "rooms", "outsidebounds", "circle room center lies outside bounds");
            }
            else
            {
                cJSON *points = cJSON_GetObjectItemCaseSensitive(room, "points");
                if (!points || !cJSON_IsArray(points) || cJSON_GetArraySize(points) < 3)
                {
                    add_error(errors, "rooms", "badpolygon", "polygon room needs at least 3 points");
                }
                else
                {
                    int n = cJSON_GetArraySize(points);
                    if (n > 256) add_error(errors, "rooms", "toomany", "polygon has at most 256 points");
                    for (int i = 0; i < n; i++)
                    {
                        if (!vec_ok(cJSON_GetArrayItem(points, i), 2) && !vec_ok(cJSON_GetArrayItem(points, i), 3))
                            add_error(errors, "rooms", "badpolygon", "polygon points are [x,z] or [x,y,z] numbers");
                    }
                    /* self-intersection: non-adjacent edges may not cross */
                    for (int i = 0; i < n; i++)
                    {
                        cJSON *p1 = cJSON_GetArrayItem(points, i);
                        cJSON *p2 = cJSON_GetArrayItem(points, (i + 1) % n);
                        for (int j = i + 2; j < n; j++)
                        {
                            if (i == 0 && j == n - 1) continue;
                            cJSON *p3 = cJSON_GetArrayItem(points, j);
                            cJSON *p4 = cJSON_GetArrayItem(points, (j + 1) % n);
                            if (vec_ok(p1, 2) && vec_ok(p2, 2) && vec_ok(p3, 2) && vec_ok(p4, 2) &&
                                segments_cross(vec_at(p1, 0), vec_at(p1, 1), vec_at(p2, 0), vec_at(p2, 1),
                                               vec_at(p3, 0), vec_at(p3, 1), vec_at(p4, 0), vec_at(p4, 1)))
                                add_error(errors, "rooms", "selfintersecting", "polygon edges cross each other");
                        }
                    }
                }
            }
            cJSON *floor = cJSON_GetObjectItemCaseSensitive(room, "floor");
            if (floor && cJSON_IsString(floor) && floors && !key_exists(floors, floor->valuestring))
                add_error(errors, "rooms", "unknownfloor", "room floor does not exist in floors");
            cJSON *audio = cJSON_GetObjectItemCaseSensitive(room, "audio");
            if (audio && (!cJSON_IsString(audio) ||
                (strcmp(audio->valuestring, "hard") != 0 && strcmp(audio->valuestring, "soft") != 0 &&
                 strcmp(audio->valuestring, "none") != 0)))
                add_error(errors, "rooms", "badaudio", "room audio must be hard, soft or none");
        }
    }

    cJSON *walls = cJSON_GetObjectItemCaseSensitive(geo, "walls");
    if (walls && !cJSON_IsArray(walls)) add_error(errors, "walls", "notanarray", "walls must be an array");
    if (walls && cJSON_GetArraySize(walls) > 4096) add_error(errors, "walls", "toomany", "at most 4096 walls");
    if (walls)
    {
        cJSON *wall = NULL;
        cJSON_ArrayForEach(wall, walls)
        {
            const char *axes[4] = {"x1", "z1", "x2", "z2"};
            for (int i = 0; i < 4; i++)
            {
                if (!is_number(cJSON_GetObjectItemCaseSensitive(wall, axes[i])))
                    add_error(errors, "walls", "badwall", "wall needs numeric x1, z1, x2, z2");
            }
        }
    }

    cJSON *doors = cJSON_GetObjectItemCaseSensitive(geo, "doors");
    if (doors && !cJSON_IsArray(doors)) add_error(errors, "doors", "notanarray", "doors must be an array");
    if (doors && cJSON_GetArraySize(doors) > 1024) add_error(errors, "doors", "toomany", "at most 1024 doors");
    if (doors)
    {
        cJSON *door = NULL;
        cJSON_ArrayForEach(door, doors)
        {
            const char *ends[2] = {"rooma", "roomb"};
            for (int i = 0; i < 2; i++)
            {
                cJSON *end = cJSON_GetObjectItemCaseSensitive(door, ends[i]);
                if (end && cJSON_IsString(end) && rooms && !key_exists(rooms, end->valuestring))
                    add_error(errors, "doors", "unknownroom", "door references a room that does not exist");
            }
            cJSON *leak = cJSON_GetObjectItemCaseSensitive(door, "audioleak");
            if (leak && (!is_number(leak) || leak->valuedouble < 0 || leak->valuedouble > 1))
                add_error(errors, "doors", "badleak", "audioleak is a number between 0 and 1");
        }
    }

    cJSON *zones = cJSON_GetObjectItemCaseSensitive(geo, "zones");
    if (zones && !cJSON_IsArray(zones)) add_error(errors, "zones", "notanarray", "zones must be an array");
    if (zones && cJSON_GetArraySize(zones) > 256) add_error(errors, "zones", "toomany", "at most 256 zones");

    cJSON *spawns = cJSON_GetObjectItemCaseSensitive(geo, "spawns");
    if (spawns && !cJSON_IsArray(spawns)) add_error(errors, "spawns", "notanarray", "spawns must be an array");
    if (spawns && cJSON_GetArraySize(spawns) > 128) add_error(errors, "spawns", "toomany", "at most 128 spawns");
    int hasdefault = 0;
    if (spawns)
    {
        cJSON *spawn = NULL;
        cJSON_ArrayForEach(spawn, spawns)
        {
            const char *axes[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++)
            {
                if (!is_number(cJSON_GetObjectItemCaseSensitive(spawn, axes[i])))
                    add_error(errors, "spawns", "badspawn", "spawn needs numeric x, y, z");
            }
            cJSON *kind = cJSON_GetObjectItemCaseSensitive(spawn, "kind");
            if (kind && cJSON_IsString(kind))
            {
                if (strcmp(kind->valuestring, "default") == 0) hasdefault = 1;
                else if (strcmp(kind->valuestring, "user") != 0 && strcmp(kind->valuestring, "clone") != 0 &&
                         strcmp(kind->valuestring, "visitor") != 0)
                    add_error(errors, "spawns", "badkind", "spawn kind must be default, user, clone or visitor");
            }
            if (publish && boundsset && is_number(cJSON_GetObjectItemCaseSensitive(spawn, "x")) &&
                is_number(cJSON_GetObjectItemCaseSensitive(spawn, "z")))
            {
                double x = cJSON_GetObjectItemCaseSensitive(spawn, "x")->valuedouble;
                double z = cJSON_GetObjectItemCaseSensitive(spawn, "z")->valuedouble;
                if (x < bmin[0] || x > bmax[0] || z < bmin[2] || z > bmax[2])
                    add_error(errors, "spawns", "outsidebounds", "spawn lies outside bounds");
            }
        }
    }
    if (publish && !hasdefault)
        add_error(errors, "spawns", "nodefault", "at least one default spawn is required to publish");

    return cJSON_GetArraySize(errors);
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

MAP *MAP_CREATE(DATABASE *db, CONFIG *config, UTIL *util, WORLD *world)
{
    MAP *v = (MAP *)calloc(1, sizeof(MAP));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    v->world = world;
    return v;
}

void MAP_DESTROY(MAP *v)
{
    free(v);
}

/* MariaDB HEX() returns uppercase; our own hashes are
 * lowercase. Normalize database hashes before comparing or
 * handing them out as ETags. */
static void lower_inplace(char *text)
{
    for (char *p = text; *p; p++)
    {
        if (*p >= 'A' && *p <= 'F') *p = (char)(*p - 'A' + 'a');
    }
}

static void respond(MAPREQUEST *request, int status, const char *json)
{
    request->httpstatus = status;
    free(request->outbody);
    request->outbody = strdup(json ? json : "");
}

static void respond_error(MAPREQUEST *request, int status, const char *text)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "code", status);
    cJSON_AddStringToObject(root, "message", text);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, status, json);
    free(json);
    cJSON_Delete(root);
}

/* Read access: session user, the Api-Token's maintainer, or a
 * public world. Axon reads with its service Api-Token, whose
 * maintainer is usually the world owner or a member. */
static int may_read(MAP *v, MAPREQUEST *request)
{
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char role[32] = "";
    int ok = 0;
    if (request->auth->sessionuserid > 0 &&
        WORLD_ACCESSROLE(v->world, conn, request->worldid, request->auth->sessionuserid, role, (int)sizeof(role))) ok = 1;
    if (!ok && request->auth->maintainerid > 0 &&
        WORLD_ACCESSROLE(v->world, conn, request->worldid, request->auth->maintainerid, role, (int)sizeof(role))) ok = 1;
    DATABASE_RELEASE(v->db, conn);
    return ok;
}

static int may_write(MAP *v, MAPREQUEST *request)
{
    if (request->auth->sessionuserid == 0) return 0;
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    int ok = WORLD_CANEDIT(v->world, conn, request->worldid, request->auth->sessionuserid);
    DATABASE_RELEASE(v->db, conn);
    return ok;
}

static int require_token(MAPREQUEST *request)
{
    if (request->auth->apitokenid == 0)
    {
        respond_error(request, 401, "missing or invalid Api-Token");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* reads                                                               */
/* ------------------------------------------------------------------ */

void MAP_GETMETA(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_read(v, request))
    {
        respond_error(request, 403, "no access to this world");
        return;
    }
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    const char *params[2] = {worldtext, worldtext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT version, HEX(geometryhash), IFNULL((SELECT renderassetref FROM worlds WHERE id = ?), '') "
        "FROM mapversions WHERE worldid = ? AND status = 'published' ORDER BY version DESC LIMIT 1",
        2, params, NULL);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "worldid", (double)request->worldid);
    if (rows && rows->rows > 0)
    {
        if (rows->cells[0][1]) lower_inplace(rows->cells[0][1]);
        cJSON_AddNumberToObject(root, "version", strtod(rows->cells[0][0], NULL));
        cJSON_AddStringToObject(root, "geometryhash", rows->cells[0][1] ? rows->cells[0][1] : "");
        cJSON_AddStringToObject(root, "renderassetref", rows->cells[0][2] ? rows->cells[0][2] : "");
    }
    else
    {
        cJSON_AddNullToObject(root, "version");
        cJSON_AddNullToObject(root, "geometryhash");
        cJSON_AddStringToObject(root, "renderassetref", "");
    }
    if (rows) DATABASE_ROWSFREE(v->db, rows);
    DATABASE_RELEASE(v->db, conn);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, 200, json);
    free(json);
    cJSON_Delete(root);
}

void MAP_GETGEOMETRY(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_read(v, request))
    {
        respond_error(request, 403, "no access to this world");
        return;
    }
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    char versiontext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    snprintf(versiontext, sizeof(versiontext), "%lld", request->version);
    DATABASE_ROWS *rows = NULL;
    if (request->version > 0)
    {
        const char *params[2] = {worldtext, versiontext};
        rows = DATABASE_SELECT(v->db, conn,
            "SELECT geometry, HEX(geometryhash) FROM mapversions "
            "WHERE worldid = ? AND version = ? AND status != 'draft'",
            2, params, NULL);
    }
    else
    {
        const char *params[1] = {worldtext};
        rows = DATABASE_SELECT(v->db, conn,
            "SELECT geometry, HEX(geometryhash) FROM mapversions "
            "WHERE worldid = ? AND status = 'published' ORDER BY version DESC LIMIT 1",
            1, params, NULL);
    }
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        respond_error(request, 404, "no published map for this world");
        return;
    }
    if (rows->cells[0][1]) lower_inplace(rows->cells[0][1]);
    const char *hash = rows->cells[0][1] ? rows->cells[0][1] : "";
    if (request->ifnonematch && UTIL_CONSTEQ(v->util, request->ifnonematch, hash))
    {
        DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        respond(request, 304, "");
        return;
    }
    free(request->etag);
    request->etag = strdup(hash);
    respond(request, 200, rows->cells[0][0] ? rows->cells[0][0] : "{}");
    DATABASE_ROWSFREE(v->db, rows);
    DATABASE_RELEASE(v->db, conn);
}

/* ------------------------------------------------------------------ */
/* JSON-RPC read (decided 2026-12-24)                                 */
/* ------------------------------------------------------------------ */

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

/* mapget: the Subworlds client (and later the web client)
 * fetches the world's current map this way - the published
 * geometry document whole, including its `objects` array
 * (Afterlife design 3A: placements and scripts live in the
 * map). Read access is the REST reads' rule, reused through
 * may_read: a session user with a role, the Api-Token's
 * maintainer with a role, or a public world. */
int MAP_MAPGET(MAP *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    long long worldid = pll(params, "worldid", 0);
    if (worldid <= 0) return fail(message, message_size, 1001, "worldid required");
    long long version = pll(params, "version", 0);

    MAPREQUEST request;
    memset(&request, 0, sizeof(request));
    request.auth = auth;
    request.worldid = worldid;
    if (!may_read(v, &request)) return fail(message, message_size, 1403, "no access to this world");

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    char versiontext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", worldid);
    snprintf(versiontext, sizeof(versiontext), "%lld", version);
    DATABASE_ROWS *rows = NULL;
    if (version > 0)
    {
        const char *selectparams[2] = {worldtext, versiontext};
        rows = DATABASE_SELECT(v->db, conn,
            "SELECT version, geometry, HEX(geometryhash) FROM mapversions "
            "WHERE worldid = ? AND version = ? AND status != 'draft'",
            2, selectparams, NULL);
    }
    else
    {
        const char *selectparams[1] = {worldtext};
        rows = DATABASE_SELECT(v->db, conn,
            "SELECT version, geometry, HEX(geometryhash) FROM mapversions "
            "WHERE worldid = ? AND status = 'published' ORDER BY version DESC LIMIT 1",
            1, selectparams, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        return fail(message, message_size, 1404, "no published map for this world");
    }
    long long foundversion = strtoll(rows->cells[0][0] ? rows->cells[0][0] : "0", NULL, 10);
    const char *geometrytext = rows->cells[0][1] ? rows->cells[0][1] : "";
    char hashbuf[80] = "";
    snprintf(hashbuf, sizeof(hashbuf), "%s", rows->cells[0][2] ? rows->cells[0][2] : "");
    lower_inplace(hashbuf);
    const char *hash = hashbuf;
    cJSON *geometry = cJSON_Parse(geometrytext);
    DATABASE_ROWSFREE(v->db, rows);
    if (!geometry) return fail(message, message_size, 1500, "stored map is not valid JSON");
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "worldid", (double)worldid);
    cJSON_AddNumberToObject(*data, "version", (double)foundversion);
    cJSON_AddStringToObject(*data, "geometryhash", hash);
    cJSON_AddItemToObject(*data, "map", geometry);
    return 0;
}

void MAP_GETDRAFT(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_write(v, request))
    {
        respond_error(request, 403, "only the owner or an editor may read the draft");
        return;
    }
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    const char *params[1] = {worldtext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT geometry, draftrevision FROM mapversions WHERE worldid = ? AND status = 'draft'",
        1, params, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        respond_error(request, 404, "this world has no draft yet");
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "worldid", (double)request->worldid);
    cJSON_AddNumberToObject(root, "draftrevision", strtod(rows->cells[0][1], NULL));
    cJSON *geometry = rows->cells[0][0] ? cJSON_Parse(rows->cells[0][0]) : NULL;
    if (geometry) cJSON_AddItemToObject(root, "geometry", geometry);
    else cJSON_AddStringToObject(root, "geometry", rows->cells[0][0] ? rows->cells[0][0] : "");
    DATABASE_ROWSFREE(v->db, rows);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, 200, json);
    free(json);
    cJSON_Delete(root);
}

/* ------------------------------------------------------------------ */
/* writes                                                              */
/* ------------------------------------------------------------------ */

void MAP_PUTDRAFT(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_write(v, request))
    {
        respond_error(request, 403, "only the owner or an editor may save the draft");
        return;
    }
    if (!request->ifmatch)
    {
        respond_error(request, 400, "If-Match with the current draftrevision is required");
        return;
    }
    long long ifmatch = strtoll(request->ifmatch, NULL, 10);
    if (!request->body)
    {
        respond_error(request, 400, "geometry body required");
        return;
    }
    if (strlen(request->body) > 2 * 1024 * 1024)
    {
        respond_error(request, 413, "geometry is larger than 2 MB");
        return;
    }
    cJSON *geo = cJSON_Parse(request->body);
    if (!geo)
    {
        respond_error(request, 400, "body is not valid JSON");
        return;
    }
    cJSON *errors = cJSON_CreateArray();
    validate_geometry(geo, 0, errors);
    if (cJSON_GetArraySize(errors) > 0)
    {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddItemToObject(root, "errors", errors);
        char *json = cJSON_PrintUnformatted(root);
        respond(request, 422, json);
        free(json);
        cJSON_Delete(root);
        cJSON_Delete(geo);
        return;
    }
    cJSON_Delete(errors);
    char *canonical = canonicalize(geo);
    cJSON_Delete(geo);
    unsigned char digest[32];
    UTIL_SHA256(v->util, canonical, digest, NULL);
    char hashhex[65];
    UTIL_SHA256HEX(v->util, canonical, hashhex);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    const char *one[1] = {worldtext};
    char draftid[32] = "";
    int hasdraft = DATABASE_CELL(v->db, conn,
        "SELECT id FROM mapversions WHERE worldid = ? AND status = 'draft'",
        1, one, NULL, draftid, (int)sizeof(draftid)) == 0;

    int status = 200;
    long long newrevision = 0;
    if (hasdraft)
    {
        char revisiontext[32];
        snprintf(revisiontext, sizeof(revisiontext), "%lld", ifmatch);
        const char *params[4] = {canonical, hashhex, worldtext, revisiontext};
        int rc = DATABASE_EXEC(v->db, conn,
            "UPDATE mapversions SET geometry = ?, geometryhash = UNHEX(?), "
            "draftrevision = draftrevision + 1 WHERE worldid = ? AND status = 'draft' AND draftrevision = ?",
            4, params, NULL);
        if (rc != 0 || DATABASE_AFFECTED(v->db, conn) == 0)
        {
            status = 409;
        }
        else
        {
            newrevision = ifmatch + 1;
        }
    }
    else
    {
        if (ifmatch != 0)
        {
            status = 409;
        }
        else
        {
            char maxversion[32] = "0";
            DATABASE_CELL(v->db, conn,
                "SELECT IFNULL(MAX(version), 0) FROM mapversions WHERE worldid = ?",
                1, one, NULL, maxversion, (int)sizeof(maxversion));
            char versiontext[32];
            char createdby[32];
            snprintf(versiontext, sizeof(versiontext), "%lld", strtoll(maxversion, NULL, 10) + 1);
            snprintf(createdby, sizeof(createdby), "%lld", request->auth->sessionuserid);
            const char *params[5] = {worldtext, versiontext, canonical, hashhex, createdby};
            int rc = DATABASE_EXEC(v->db, conn,
                "INSERT INTO mapversions (worldid, version, status, geometry, geometryhash, draftrevision, createdby) "
                "VALUES (?, ?, 'draft', ?, UNHEX(?), 1, ?)",
                5, params, NULL);
            if (rc != 0) status = 500;
            else newrevision = 1;
        }
    }
    if (status == 200)
    {
        char target[64];
        snprintf(target, sizeof(target), "worlds:%lld", request->worldid);
        DATABASE_AUDIT(v->db, conn, "audit", request->auth->sessionuserid,
                       request->auth->apitokenid, "mapdraft", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    free(canonical);
    if (status == 409)
    {
        respond_error(request, 409, "draft was changed by someone else, reload it");
        return;
    }
    if (status != 200)
    {
        respond_error(request, 500, "could not save draft");
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "worldid", (double)request->worldid);
    cJSON_AddNumberToObject(root, "draftrevision", (double)newrevision);
    cJSON_AddStringToObject(root, "geometryhash", hashhex);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, 200, json);
    free(json);
    cJSON_Delete(root);
}

void MAP_PUBLISH(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_write(v, request))
    {
        respond_error(request, 403, "only the owner or an editor may publish the map");
        return;
    }
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    const char *one[1] = {worldtext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, version, geometry, HEX(geometryhash) FROM mapversions WHERE worldid = ? AND status = 'draft'",
        1, one, NULL);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        respond_error(request, 404, "this world has no draft to publish");
        return;
    }
    long long draftid = strtoll(rows->cells[0][0], NULL, 10);
    long long version = strtoll(rows->cells[0][1], NULL, 10);
    char *geometry = rows->cells[0][2] ? strdup(rows->cells[0][2]) : strdup("{}");
    char hashhex[65];
    snprintf(hashhex, sizeof(hashhex), "%s", rows->cells[0][3] ? rows->cells[0][3] : "");
    lower_inplace(hashhex);
    DATABASE_ROWSFREE(v->db, rows);

    cJSON *geo = cJSON_Parse(geometry);
    cJSON *errors = cJSON_CreateArray();
    validate_geometry(geo, 1, errors);
    cJSON_Delete(geo);
    if (cJSON_GetArraySize(errors) > 0)
    {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddItemToObject(root, "errors", errors);
        char *json = cJSON_PrintUnformatted(root);
        respond(request, 422, json);
        free(json);
        cJSON_Delete(root);
        free(geometry);
        DATABASE_RELEASE(v->db, conn);
        return;
    }
    cJSON_Delete(errors);

    /* publish: flip the draft to published, open a fresh draft
     * from it - one transaction (datamodel 4.5) */
    char draftidtext[32];
    char versiontext[32];
    char createdby[32];
    snprintf(draftidtext, sizeof(draftidtext), "%lld", draftid);
    snprintf(versiontext, sizeof(versiontext), "%lld", version + 1);
    snprintf(createdby, sizeof(createdby), "%lld", request->auth->sessionuserid);
    DATABASE_BEGIN(v->db, conn);
    const char *p1[1] = {draftidtext};
    int rc = DATABASE_EXEC(v->db, conn,
        "UPDATE mapversions SET status = 'published', publishedat = NOW() WHERE id = ? AND status = 'draft'",
        1, p1, NULL);
    if (rc == 0)
    {
        const char *p2[5] = {worldtext, versiontext, geometry, hashhex, createdby};
        rc = DATABASE_EXEC(v->db, conn,
            "INSERT INTO mapversions (worldid, version, status, geometry, geometryhash, draftrevision, createdby) "
            "VALUES (?, ?, 'draft', ?, UNHEX(?), 1, ?)",
            5, p2, NULL);
    }
    if (rc != 0)
    {
        DATABASE_ROLLBACK(v->db, conn);
        free(geometry);
        DATABASE_RELEASE(v->db, conn);
        respond_error(request, 500, "publish failed");
        return;
    }
    DATABASE_COMMIT(v->db, conn);
    char target[64];
    snprintf(target, sizeof(target), "worlds:%lld", request->worldid);
    DATABASE_AUDIT(v->db, conn, "audit", request->auth->sessionuserid,
                   request->auth->apitokenid, "mappublish", NULL, target, NULL);
    DATABASE_RELEASE(v->db, conn);
    free(geometry);
    E("map: published world=%lld version=%lld", request->worldid, version);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "worldid", (double)request->worldid);
    cJSON_AddNumberToObject(root, "version", (double)version);
    cJSON_AddStringToObject(root, "geometryhash", hashhex);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, 200, json);
    free(json);
    cJSON_Delete(root);
}

void MAP_ROLLBACK(MAP *v, MAPREQUEST *request)
{
    if (!require_token(request)) return;
    if (!may_write(v, request))
    {
        respond_error(request, 403, "only the owner or an editor may roll the map back");
        return;
    }
    long long targetversion = 0;
    if (request->body)
    {
        cJSON *body = cJSON_Parse(request->body);
        if (body)
        {
            cJSON *item = cJSON_GetObjectItemCaseSensitive(body, "version");
            if (item && cJSON_IsNumber(item)) targetversion = (long long)item->valuedouble;
            cJSON_Delete(body);
        }
    }
    if (targetversion <= 0)
    {
        respond_error(request, 400, "body {version} of a published version is required");
        return;
    }
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char worldtext[32];
    char versiontext[32];
    snprintf(worldtext, sizeof(worldtext), "%lld", request->worldid);
    snprintf(versiontext, sizeof(versiontext), "%lld", targetversion);
    const char *params[2] = {worldtext, versiontext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT geometry, HEX(geometryhash) FROM mapversions "
        "WHERE worldid = ? AND version = ? AND status != 'draft'",
        2, params, NULL);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        respond_error(request, 404, "published version not found");
        return;
    }
    char *geometry = rows->cells[0][0] ? strdup(rows->cells[0][0]) : strdup("{}");
    char hashhex[65];
    snprintf(hashhex, sizeof(hashhex), "%s", rows->cells[0][1] ? rows->cells[0][1] : "");
    lower_inplace(hashhex);
    DATABASE_ROWSFREE(v->db, rows);

    /* rollback = republish the older geometry as the newest
     * published version, so the active version stays "the
     * highest published" (datamodel 3.5) */
    const char *one[1] = {worldtext};
    char maxversion[32] = "0";
    DATABASE_CELL(v->db, conn, "SELECT IFNULL(MAX(version), 0) FROM mapversions WHERE worldid = ?",
                  1, one, NULL, maxversion, (int)sizeof(maxversion));
    long long newversion = strtoll(maxversion, NULL, 10) + 1;
    char newversiontext[32];
    char createdby[32];
    snprintf(newversiontext, sizeof(newversiontext), "%lld", newversion);
    snprintf(createdby, sizeof(createdby), "%lld", request->auth->sessionuserid);
    const char *iparams[5] = {worldtext, newversiontext, geometry, hashhex, createdby};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO mapversions (worldid, version, status, geometry, geometryhash, draftrevision, createdby, publishedat) "
        "VALUES (?, ?, 'published', ?, UNHEX(?), 1, ?, NOW())",
        5, iparams, NULL);
    if (rc == 0)
    {
        char target[64];
        snprintf(target, sizeof(target), "worlds:%lld", request->worldid);
        DATABASE_AUDIT(v->db, conn, "audit", request->auth->sessionuserid,
                       request->auth->apitokenid, "maprollback", NULL, target, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
    free(geometry);
    if (rc != 0)
    {
        respond_error(request, 500, "rollback failed");
        return;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "worldid", (double)request->worldid);
    cJSON_AddNumberToObject(root, "version", (double)newversion);
    cJSON_AddNumberToObject(root, "fromversion", (double)targetversion);
    cJSON_AddStringToObject(root, "geometryhash", hashhex);
    char *json = cJSON_PrintUnformatted(root);
    respond(request, 200, json);
    free(json);
    cJSON_Delete(root);
}
