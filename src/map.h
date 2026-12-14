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

void MAP_GETMETA(MAP *v, MAPREQUEST *request);
void MAP_GETGEOMETRY(MAP *v, MAPREQUEST *request);
void MAP_GETDRAFT(MAP *v, MAPREQUEST *request);
void MAP_PUTDRAFT(MAP *v, MAPREQUEST *request);
void MAP_PUBLISH(MAP *v, MAPREQUEST *request);
void MAP_ROLLBACK(MAP *v, MAPREQUEST *request);
