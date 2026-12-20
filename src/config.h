#pragma once

/*
 * config - runtime configuration for the Yvonta API.
 *
 * Loaded from a simple key=value file (see yvontaapi.conf.example),
 * then overridden by environment variables of the same name in
 * capitals with a YVONTA_ prefix (YVONTA_DBHOST, ...). No secrets
 * live in code: the database password and the Mollie api key come
 * from the file or the environment only.
 *
 * Credit packs and per-stage prices live here (config/code, not
 * the database — datamodel section 3.6). 1 credit = 1 eurocent
 * (decided 2026-12-14), so a pack's price in cents equals its
 * credits. Per-stage prices are placeholders Dirk fills in: a
 * usage report of `units` costs units * pricenumber / pricedenom
 * credits for its stage, at least 1 credit when units > 0.
 */

#define CONFIG_MAX_PACKS 16
#define CONFIG_MAX_STAGES 16

typedef struct {
    char name[64];
    long long credits;
} CONFIG_PACK;

typedef struct {
    char stage[32];
    long long pricenumber;
    long long pricedenom;
} CONFIG_PRICE;

typedef struct {
    int port;
    char dbhost[128];
    int dbport;
    char dbuser[128];
    char dbpass[256];
    char dbname[128];
    int dbpool;
    char mollieapikey[256];
    char publicbaseurl[512];
    int mollietestmode;      /* 1: Mollie replaced by a local test double */
    long long sandboxgrant;  /* free test credits on first sandbox token */
    long long maxunitsperreport;
    int allowmaintainerregister; /* 0: maintainer signup is manual (v1) */
    CONFIG_PACK packs[CONFIG_MAX_PACKS];
    int packcount;
    CONFIG_PRICE prices[CONFIG_MAX_STAGES];
    int pricecount;
} CONFIG;

/* Reads the file at path (may be NULL or missing), then the
 * environment, then fills defaults. Always returns a config. */
CONFIG *CONFIG_CREATE(const char *path);
void CONFIG_DESTROY(CONFIG *v);

/* Finds a pack by name, NULL when unknown. */
CONFIG_PACK *CONFIG_FINDPACK(CONFIG *v, const char *name);

/* Credits charged for `units` of `stage`; -1 when the stage is
 * unknown, 0 when the stage is free. */
long long CONFIG_PRICEFOR(CONFIG *v, const char *stage, long long units);
