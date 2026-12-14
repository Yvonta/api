#pragma once

/*
 * mollie - the Mollie payments API (design 8.2: Mollie first,
 * iDEAL + cards, hosted checkout).
 *
 * Only two calls are needed: create a payment (the maintainer
 * pays on Mollie's hosted page) and fetch a payment (the
 * webhook handler verifies the real status server-side - the
 * balance is credited only on a verified paid payment, never
 * on client say-so). The api key comes from config/environment,
 * never from code.
 *
 * Test mode (config mollietestmode=1, for local development
 * without a key): CREATEPAYMENT returns a locally generated
 * payment id and a checkout URL on this server, and GETPAYMENT
 * reports such payments as paid. It exists so the purchase ->
 * webhook -> credit flow can be exercised end to end; it is
 * off by default and must stay off in production.
 */

#include "config.h"

typedef struct {
    CONFIG *config;
    long long counter; /* test-mode payment sequence */
} MOLLIE;

MOLLIE *MOLLIE_CREATE(CONFIG *config);
void MOLLIE_DESTROY(MOLLIE *v);

/* Creates a payment of amountcents eurocents. On success
 * paymentid and checkouturl are filled. metadata is sent to
 * Mollie as our purchase id. Returns 0 on success. */
int MOLLIE_CREATEPAYMENT(MOLLIE *v, long long amountcents, const char *description,
                         const char *metadata, char *paymentid, int paymentid_size,
                         char *checkouturl, int checkouturl_size);

/* Fetches a payment. statusout gets Mollie's status word
 * (paid, open, pending, failed, canceled, expired, ...);
 * rawjson (when given) receives the full payment object for
 * the purchases.webhookpayload audit column - caller frees.
 * Returns 0 on success. */
int MOLLIE_GETPAYMENT(MOLLIE *v, const char *paymentid, char *statusout, int statusout_size,
                      char **rawjson);
