#pragma once

/*
 * jsonrpc - the JSON-RPC 2.0 surface (design section 3).
 *
 * One POST endpoint; the envelope and the double result
 * convention are EgoLink's: the response carries
 * result {code, message, data} and success is code == 0 at
 * both levels. Auth is resolved here once per request - the
 * Api-Token header identifies the app/maintainer, the login
 * sessionid arrives as a cookie - and handlers receive the
 * filled TOKENAUTH. Method names are the proven ones
 * (register, login, logout, isloggedin, balance, userstats,
 * presona - spelling is protocol) plus the finishing-work
 * methods of design 3.2/5/8 (userresolve, clonecreate, ...).
 */

#include "clone.h"
#include "config.h"
#include "credits.h"
#include "database.h"
#include "map.h"
#include "token.h"
#include "user.h"
#include "util.h"
#include "world.h"

typedef struct {
    DATABASE *db;
    CONFIG *config;
    UTIL *util;
    USER *user;
    TOKEN *token;
    CLONE *clone;
    WORLD *world;
    MAP *map;
    CREDITS *credits;
} JSONRPC;

JSONRPC *JSONRPC_CREATE(DATABASE *db, CONFIG *config, UTIL *util,
                        USER *user, TOKEN *token, CLONE *clone,
                        WORLD *world, MAP *map, CREDITS *credits);
void JSONRPC_DESTROY(JSONRPC *v);

/* Handles one request body. apitoken/sessionid are the raw
 * header values (either may be NULL). Returns a malloc'd
 * response body. When login/register created a session,
 * *setcookie receives a malloc'd sessionid for the Set-Cookie
 * header (the raw value is also in result.data, as EgoLink
 * expects); otherwise *setcookie is NULL. */
char *JSONRPC_HANDLE(JSONRPC *v, const char *body, const char *apitoken,
                     const char *sessionid, const char *clientip, char **setcookie);

/* Fills a TOKENAUTH from raw header values (shared with the
 * REST map/webhook routes in httpserver.c). */
void JSONRPC_FILLAUTH(JSONRPC *v, TOKENAUTH *auth, const char *apitoken,
                      const char *sessionid, const char *clientip);
