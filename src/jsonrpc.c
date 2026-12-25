#include "jsonrpc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "log.h"

JSONRPC *JSONRPC_CREATE(DATABASE *db, CONFIG *config, UTIL *util,
                        USER *user, TOKEN *token, CLONE *clone,
                        WORLD *world, MAP *map, CREDITS *credits)
{
    JSONRPC *v = (JSONRPC *)calloc(1, sizeof(JSONRPC));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    v->user = user;
    v->token = token;
    v->clone = clone;
    v->world = world;
    v->map = map;
    v->credits = credits;
    return v;
}

void JSONRPC_DESTROY(JSONRPC *v)
{
    free(v);
}

void JSONRPC_FILLAUTH(JSONRPC *v, TOKENAUTH *auth, const char *apitoken,
                      const char *sessionid, const char *clientip)
{
    memset(auth, 0, sizeof(TOKENAUTH));
    snprintf(auth->clientip, sizeof(auth->clientip), "%s", clientip ? clientip : "");
    if (apitoken && *apitoken)
    {
        int rc = TOKEN_RESOLVEAPITOKEN(v->token, apitoken, auth);
        if (rc == -2) auth->apitokenid = -2; /* rate limited */
        else if (rc != 0) auth->apitokenid = 0;
    }
    if (sessionid && *sessionid)
    {
        char type[16] = "";
        long long id = USER_VALIDATESESSION(v->user, sessionid, type, (int)sizeof(type));
        if (id > 0)
        {
            auth->sessionuserid = id;
            snprintf(auth->sessiontype, sizeof(auth->sessiontype), "%s", type);
            snprintf(auth->sessionraw, sizeof(auth->sessionraw), "%s", sessionid);
        }
    }
}

typedef int (*HANDLER)(void *module, TOKENAUTH *auth, cJSON *params,
                       cJSON **data, char *message, int message_size);

char *JSONRPC_HANDLE(JSONRPC *v, const char *body, const char *apitoken,
                     const char *sessionid, const char *clientip, char **setcookie)
{
    *setcookie = NULL;
    cJSON *request = body ? cJSON_Parse(body) : NULL;
    if (!request)
    {
        cJSON *response = cJSON_CreateObject();
        cJSON_AddStringToObject(response, "jsonrpc", "2.0");
        cJSON_AddNullToObject(response, "result");
        cJSON *error = cJSON_AddObjectToObject(response, "error");
        cJSON_AddNumberToObject(error, "code", -32700);
        cJSON_AddStringToObject(error, "message", "parse error");
        cJSON_AddNullToObject(response, "id");
        char *out = cJSON_PrintUnformatted(response);
        cJSON_Delete(response);
        return out;
    }
    cJSON *methoditem = cJSON_GetObjectItemCaseSensitive(request, "method");
    cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
    cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    const char *method = methoditem && cJSON_IsString(methoditem) ? methoditem->valuestring : "";
    if (!params || !cJSON_IsObject(params)) params = cJSON_CreateObject();
    else cJSON_DetachItemViaPointer(request, params);

    TOKENAUTH auth;
    JSONRPC_FILLAUTH(v, &auth, apitoken, sessionid, clientip);

    int code = 0;
    char message[256] = "ok";
    cJSON *data = NULL;
    void *module = NULL;
    HANDLER handler = NULL;

    if (auth.apitokenid == -2)
    {
        code = 1429;
        snprintf(message, sizeof(message), "rate limit exceeded for this Api-Token");
    }
    else if (strcmp(method, "register") == 0) { module = v->user; handler = (HANDLER)USER_REGISTER; }
    else if (strcmp(method, "login") == 0) { module = v->user; handler = (HANDLER)USER_LOGIN; }
    else if (strcmp(method, "logout") == 0) { module = v->user; handler = (HANDLER)USER_LOGOUT; }
    else if (strcmp(method, "isloggedin") == 0) { module = v->user; handler = (HANDLER)USER_ISLOGGEDIN; }
    else if (strcmp(method, "balance") == 0) { module = v->user; handler = (HANDLER)USER_BALANCE; }
    else if (strcmp(method, "userstats") == 0) { module = v->user; handler = (HANDLER)USER_USERSTATS; }
    else if (strcmp(method, "persona") == 0) { module = v->user; handler = (HANDLER)USER_PERSONA; }
    else if (strcmp(method, "apitokencreate") == 0) { module = v->token; handler = (HANDLER)TOKEN_APITOKENCREATE; }
    else if (strcmp(method, "apitokenlist") == 0) { module = v->token; handler = (HANDLER)TOKEN_APITOKENLIST; }
    else if (strcmp(method, "apitokenrevoke") == 0) { module = v->token; handler = (HANDLER)TOKEN_APITOKENREVOKE; }
    else if (strcmp(method, "useridissue") == 0) { module = v->token; handler = (HANDLER)TOKEN_USERIDISSUE; }
    else if (strcmp(method, "useridrevoke") == 0) { module = v->token; handler = (HANDLER)TOKEN_USERIDREVOKE; }
    else if (strcmp(method, "userresolve") == 0) { module = v->token; handler = (HANDLER)TOKEN_USERRESOLVE; }
    else if (strcmp(method, "clonecreate") == 0) { module = v->clone; handler = (HANDLER)CLONE_CLONECREATE; }
    else if (strcmp(method, "cloneupdate") == 0) { module = v->clone; handler = (HANDLER)CLONE_CLONEUPDATE; }
    else if (strcmp(method, "clonelist") == 0) { module = v->clone; handler = (HANDLER)CLONE_CLONELIST; }
    else if (strcmp(method, "cloneget") == 0) { module = v->clone; handler = (HANDLER)CLONE_CLONEGET; }
    else if (strcmp(method, "clonedelete") == 0) { module = v->clone; handler = (HANDLER)CLONE_CLONEDELETE; }
    else if (strcmp(method, "worldcreate") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDCREATE; }
    else if (strcmp(method, "worldupdate") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDUPDATE; }
    else if (strcmp(method, "worldget") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDGET; }
    else if (strcmp(method, "worldlist") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDLIST; }
    else if (strcmp(method, "worlddelete") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDDELETE; }
    else if (strcmp(method, "worldmemberadd") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDMEMBERADD; }
    else if (strcmp(method, "worldmemberremove") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDMEMBERREMOVE; }
    else if (strcmp(method, "worldmemberlist") == 0) { module = v->world; handler = (HANDLER)WORLD_WORLDMEMBERLIST; }
    else if (strcmp(method, "mapget") == 0) { module = v->map; handler = (HANDLER)MAP_MAPGET; }
    else if (strcmp(method, "usagereport") == 0) { module = v->credits; handler = (HANDLER)CREDITS_USAGEREPORT; }
    else if (strcmp(method, "purchasecreate") == 0) { module = v->credits; handler = (HANDLER)CREDITS_PURCHASECREATE; }
    else if (strcmp(method, "purchaselist") == 0) { module = v->credits; handler = (HANDLER)CREDITS_PURCHASELIST; }
    else if (strcmp(method, "ledgerlist") == 0) { module = v->credits; handler = (HANDLER)CREDITS_LEDGERLIST; }
    else
    {
        code = -32601;
        snprintf(message, sizeof(message), "method not found");
    }

    if (handler)
    {
        code = handler(module, &auth, params, &data, message, (int)sizeof(message));
        if (code != 0 && data)
        {
            cJSON_Delete(data);
            data = NULL;
        }
        if (code == 0 && !data) data = cJSON_CreateObject();
    }

    if (code == 0 && data)
    {
        cJSON *sessionitem = cJSON_GetObjectItemCaseSensitive(data, "sessionid");
        if (sessionitem && cJSON_IsString(sessionitem))
            *setcookie = strdup(sessionitem->valuestring);
    }

    cJSON *response = cJSON_CreateObject();
    cJSON_AddStringToObject(response, "jsonrpc", "2.0");
    cJSON *result = cJSON_AddObjectToObject(response, "result");
    cJSON_AddNumberToObject(result, "code", code);
    cJSON_AddStringToObject(result, "message", message);
    if (data) cJSON_AddItemToObject(result, "data", data);
    else cJSON_AddNullToObject(result, "data");
    cJSON_AddNullToObject(response, "error");
    if (id) cJSON_AddItemToObject(response, "id", cJSON_Duplicate(id, 1));
    else cJSON_AddNullToObject(response, "id");
    char *out = cJSON_PrintUnformatted(response);
    cJSON_Delete(response);
    cJSON_Delete(params);
    cJSON_Delete(request);
    return out;
}
