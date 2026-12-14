#pragma once

/*
 * httpserver - the HTTP front door (libmicrohttpd).
 *
 * Routes:
 *   POST /appapi/v2            the JSON-RPC endpoint (jsonrpc.c)
 *   POST /webhooks/mollie      Mollie webhook (credits.c)
 *   GET  /v1/worlds/{id}/map            map metadata (map.c)
 *   GET  /v1/worlds/{id}/map/geometry   map geometry, ETag
 *   GET  /v1/worlds/{id}/map/draft      the working draft
 *   PUT  /v1/worlds/{id}/map/draft      save draft (If-Match)
 *   POST /v1/worlds/{id}/map/publish    publish the draft
 *   POST /v1/worlds/{id}/map/rollback   republish an old version
 *   GET  /                              service name + version
 *
 * The sessionid cookie is accepted in both shapes clients use:
 * the raw value as the whole Cookie header (EgoLink) and the
 * usual sessionid=<value> pair.
 */

#include "config.h"
#include "credits.h"
#include "jsonrpc.h"
#include "map.h"

typedef struct {
    CONFIG *config;
    JSONRPC *jsonrpc;
    MAP *map;
    CREDITS *credits;
    void *daemon; /* struct MHD_Daemon, opaque here */
} HTTPSERVER;

HTTPSERVER *HTTPSERVER_CREATE(CONFIG *config, JSONRPC *jsonrpc, MAP *map, CREDITS *credits);
void HTTPSERVER_DESTROY(HTTPSERVER *v);
int HTTPSERVER_START(HTTPSERVER *v);
void HTTPSERVER_STOP(HTTPSERVER *v);
