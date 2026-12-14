#pragma once

/*
 * clone - clone records: `users` rows with type=clone.
 *
 * A clone row carries ownerid, name, role/persona text, voice,
 * avatar reference, consent flags and schedule - all on the one
 * row (design 3.2). This module creates, edits, lists and
 * soft-deletes those rows for their owner, and serves the
 * Brains-facing fetch: Api-Token + the clone's own `userid`
 * login token in, the full row (including consentcloud) out.
 * There is deliberately no memory or transcript function here:
 * a clone's history lives in Brains (decided 2026-12-14).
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
} CLONE;

CLONE *CLONE_CREATE(DATABASE *db, CONFIG *config, UTIL *util);
void CLONE_DESTROY(CLONE *v);

int CLONE_CLONECREATE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CLONE_CLONEUPDATE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CLONE_CLONELIST(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CLONE_CLONEGET(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CLONE_CLONEDELETE(CLONE *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
