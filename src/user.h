#pragma once

/*
 * user - the one `users` table: accounts, login sessions and
 * the proven EgoLink methods.
 *
 * register / login / logout / isloggedin / balance / userstats /
 * presona (spelling is protocol, design 3.1). Maintainer and
 * user rows log in with email + password (Argon2id); the
 * sessionid is a 256-bit random value, stored as SHA-256 in
 * `sessions`, valid 30 days, sent by clients as a cookie next
 * to the Api-Token header (decided 2026-12-14). Clone rows
 * never log in here - they authenticate with a `userid` token
 * (see token.c). `presona` is a clone-row fetch only; prompt
 * assembly is Brains work.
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
} USER;

USER *USER_CREATE(DATABASE *db, CONFIG *config, UTIL *util);
void USER_DESTROY(USER *v);

/* Validates a login sessionid. Returns the users.id (and the
 * row type in typeout) or 0 when the session is not valid. */
long long USER_VALIDATESESSION(USER *v, const char *sessionid, char *typeout, int typeout_size);

int USER_REGISTER(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_LOGIN(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_LOGOUT(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_ISLOGGEDIN(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_BALANCE(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_USERSTATS(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int USER_PRESONA(USER *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
