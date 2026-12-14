#pragma once

/*
 * credits - buying and spending credits (design section 8).
 *
 * The maintainer pays. Buying: purchasecreate starts a Mollie
 * hosted checkout for a config pack (1 credit = 1 eurocent,
 * decided 2026-12-14); the balance is credited only by the
 * Mollie webhook after the payment status is verified with
 * Mollie server-side, in one transaction with the append-only
 * `creditledger` row. Spending: usagereport - Brains reports
 * LLM usage, Axon reports STT/TTS usage - authenticated by
 * Api-Token + the reporter's `userid`, idempotent on
 * requestid, late reports accepted up to 24 hours, and the
 * balance never goes negative (a debit is capped at the
 * balance; the shortfall is reported back, not hidden).
 */

#include <cjson/cJSON.h>

#include "config.h"
#include "database.h"
#include "mollie.h"
#include "token.h"
#include "util.h"

typedef struct {
    DATABASE *db;
    CONFIG *config;
    UTIL *util;
    MOLLIE *mollie;
} CREDITS;

CREDITS *CREDITS_CREATE(DATABASE *db, CONFIG *config, UTIL *util, MOLLIE *mollie);
void CREDITS_DESTROY(CREDITS *v);

int CREDITS_PURCHASECREATE(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CREDITS_PURCHASELIST(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CREDITS_LEDGERLIST(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);
int CREDITS_USAGEREPORT(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size);

/* Mollie webhook (REST, form field id=<paymentid>). Always
 * answers 200 once the payment is known, so Mollie stops
 * retrying; verification happens by fetching the payment. */
void CREDITS_WEBHOOK(CREDITS *v, const char *paymentid, int *httpstatus, char **outbody);
