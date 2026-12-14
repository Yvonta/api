#pragma once

/*
 * world - world records and membership.
 *
 * A world is an API record: id, ownerid, name, rules JSON
 * (hearing/nearby radii, autonomy rules), renderassetref and a
 * public flag (design 3.2). Membership is `worldmembers` with a
 * userid of any type and a role of editor/member/visitor/
 * banned; the owner needs no member row. Axon enforces these
 * definitions live; this module only stores them. The map that
 * belongs to a world lives in map.c.
 */

#include <cjson/cJSON.h>

#include "config.h"
#include "database.h"
#include "token.h"
#include "util.h"

typedef struct {
    DATABASE *db;
    CONFIG *config;
    UTIL *util;
} WORLD;

WORLD *WORLD_CREATE(DATABASE *db, CONFIG *config, UTIL *util);
void WORLD_DESTROY(WORLD *v);

/* Access role of a user in a world: "owner", the member role,
 * "public" for a public world the user is not a member of, or
 * "" for no access. Returns 1 when there is any access. */
int WORLD_ACCESSROLE(WORLD *v, MYSQL *conn, long long worldid, long long userid,
                     char *out, int out_size);
/* 1 when the user may edit the world and its map (owner/editor). */
int WORLD_CANEDIT(WORLD *v, MYSQL *conn, long long worldid, long long userid);

int WORLD_WORLDCREATE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDUPDATE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDGET(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDLIST(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDDELETE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDMEMBERADD(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDMEMBERREMOVE(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int WORLD_WORLDMEMBERLIST(WORLD *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
