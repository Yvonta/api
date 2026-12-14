#pragma once

/*
 * token - Api-Tokens and the `userid` login tokens.
 *
 * Two different credentials live here (design section 2):
 *  - the Api-Token (header) identifies a maintainer's app;
 *    apitokens rows, SHA-256 at rest, shown once, one per app.
 *  - the `userid` login token identifies a participant (a user
 *    row or a clone row) within that Api-Token's scope; it is
 *    stored only as userhash on the users row, is long-lived,
 *    revocable, and is what Axon presents at hello.
 *
 * TOKEN_USERRESOLVE is the Axon hot path: apikey + userid in,
 * a connection-scoped sessionid plus id/type/name/world and
 * permissions out - and for a clone also voiceid,
 * voicesampleref and consentcloud. No persona, no memories,
 * no balance ever go to Axon (decided 2026-12-14).
 *
 * TOKENAUTH is the per-request auth context the jsonrpc layer
 * fills in and every handler reads.
 */

#include <cjson/cJSON.h>

#include "config.h"
#include "database.h"
#include "util.h"

typedef struct {
    long long apitokenid;   /* 0 = no valid Api-Token presented */
    long long maintainerid; /* owner of the Api-Token (the payer) */
    int sandbox;            /* the Api-Token is a sandbox token */
    long long sessionuserid; /* 0 = no valid login session */
    char sessiontype[16];   /* maintainer / user, empty = none */
    char sessionraw[128];   /* the presented sessionid, memory only,
                               never logged; logout needs it */
    char clientip[64];
} TOKENAUTH;

typedef struct {
    DATABASE *db;
    CONFIG *config;
    UTIL *util;
    void *lock; /* pthread_mutex_t for the rate-limit table */
    long long ratetoken[64];
    long long ratewindow[64];
    int ratecount[64];
} TOKEN;

TOKEN *TOKEN_CREATE(DATABASE *db, CONFIG *config, UTIL *util);
void TOKEN_DESTROY(TOKEN *v);

/* Looks the presented Api-Token up by hash and fills auth.
 * Returns 0 on success. The raw token is never logged. */
int TOKEN_RESOLVEAPITOKEN(TOKEN *v, const char *apitoken, TOKENAUTH *auth);

/* Fixed-window per-token rate limit (apitokens.ratelimitperminute).
 * Returns 1 when the call is allowed. */
int TOKEN_RATELIMIT(TOKEN *v, long long apitokenid, int perminute);

/* JSON-RPC handlers. Each returns a result code (0 = ok) and on
 * success sets *data to a new cJSON object the caller owns. On
 * failure *message explains it (never contains a credential). */
int TOKEN_APITOKENCREATE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int TOKEN_APITOKENLIST(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int TOKEN_APITOKENREVOKE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int TOKEN_USERIDISSUE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int TOKEN_USERIDREVOKE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int TOKEN_USERRESOLVE(TOKEN *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
