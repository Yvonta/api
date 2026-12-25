#pragma once

/*
 * map - a world's presence/audio geometry (datamodel 3.5).
 *
 * One map per world, stored as versions in `mapversions`: a
 * draft the owner/editors work on, immutable published versions
 * Axon pins per reality. Geometry is one JSON document; the API
 * parses, validates and re-serializes it canonically (sorted
 * keys, fixed number formatting) before storing, so the SHA-256
 * `geometryhash` - the ETag and Axon's cache key - is stable.
 *
 * These are REST handlers (design 3.2 recommendation: geometry
 * documents are resources with ETags), not JSON-RPC. Reads take
 * an Api-Token (Axon service token) or a member session; writes
 * take a login session of the owner or an editor member, and
 * every write lands in the `log` table.
 *
 * One JSON-RPC read joins them (decided 2026-12-24: map and
 * object access runs as JSON-RPC methods on /appapi/v2):
 * MAP_MAPGET below hands a client the world's current
 * published map document - the geometry above plus the
 * `objects` array of §3A of the Afterlife design (placements
 * and JavaScript scripts of the smart objects) - in the
 * {code, message, data} envelope every other method uses.
 */

#include "config.h"
#include "database.h"
#include "token.h"
#include "util.h"
#include "world.h"

/* One REST request/response exchange, filled by the handlers. */
typedef struct {
    TOKENAUTH *auth;
    long long worldid;
    long long version;       /* ?version= for geometry, 0 = latest */
    const char *ifmatch;     /* If-Match header (draftrevision) */
    const char *ifnonematch; /* If-None-Match header (ETag) */
    const char *body;        /* request body, may be NULL */
    int httpstatus;          /* out: HTTP status code */
    char *outbody;           /* out: malloc'd response body */
    char *etag;              /* out: malloc'd ETag value or NULL */
} MAPREQUEST;

typedef struct {
    DATABASE *db;
    CONFIG *config;
    UTIL *util;
    WORLD *world;
} MAP;

MAP *MAP_CREATE(DATABASE *db, CONFIG *config, UTIL *util, WORLD *world);
void MAP_DESTROY(MAP *v);

/* JSON-RPC mapget (params: worldid, optional version):
 * the world's latest published map document (or the asked
 * non-draft version) as data.map, with data.worldid,
 * data.version and data.geometryhash beside it. Same read
 * access as the REST reads; 1404 when the world has no
 * published map. */
int MAP_MAPGET(MAP *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);

void MAP_GETMETA(MAP *v, MAPREQUEST *request);
void MAP_GETGEOMETRY(MAP *v, MAPREQUEST *request);
void MAP_GETDRAFT(MAP *v, MAPREQUEST *request);
void MAP_PUTDRAFT(MAP *v, MAPREQUEST *request);
void MAP_PUBLISH(MAP *v, MAPREQUEST *request);
void MAP_ROLLBACK(MAP *v, MAPREQUEST *request);
