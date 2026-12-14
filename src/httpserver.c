#include "httpserver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <netinet/in.h>
#include <sys/socket.h>

#include <microhttpd.h>

#include "log.h"

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} BODYBUF;

static void body_append(BODYBUF *buf, const char *data, size_t size)
{
    if (buf->length + size + 1 > buf->capacity)
    {
        size_t capacity = buf->capacity ? buf->capacity : 1024;
        while (buf->length + size + 1 > capacity) capacity *= 2;
        buf->data = (char *)realloc(buf->data, capacity);
        buf->capacity = capacity;
    }
    memcpy(buf->data + buf->length, data, size);
    buf->length += size;
    buf->data[buf->length] = '\0';
}

static enum MHD_Result respond(struct MHD_Connection *connection, int status,
                               const char *contenttype, const char *body,
                               const char *etag, const char *setcookie)
{
    size_t length = body ? strlen(body) : 0;
    struct MHD_Response *response = MHD_create_response_from_buffer(
        length, (void *)(body ? body : ""), MHD_RESPMEM_MUST_COPY);
    if (!response) return MHD_NO;
    if (contenttype) MHD_add_response_header(response, "Content-Type", contenttype);
    if (etag) MHD_add_response_header(response, "ETag", etag);
    if (setcookie)
    {
        char cookie[256];
        snprintf(cookie, sizeof(cookie), "sessionid=%s; Path=/; HttpOnly; Max-Age=2592000", setcookie);
        MHD_add_response_header(response, "Set-Cookie", cookie);
    }
    enum MHD_Result rc = MHD_queue_response(connection, (unsigned int)status, response);
    MHD_destroy_response(response);
    return rc;
}

/* The sessionid arrives as a cookie: either the raw value as
 * the whole Cookie header (EgoLink's StoredCookie) or a
 * sessionid=<value> pair among others. */
static void extract_sessionid(struct MHD_Connection *connection, char *out, int out_size)
{
    out[0] = '\0';
    const char *cookie = MHD_lookup_connection_value(connection, MHD_COOKIE_KIND, "sessionid");
    if (cookie && *cookie)
    {
        snprintf(out, (size_t)out_size, "%s", cookie);
        return;
    }
    const char *header = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "Cookie");
    if (header && *header && !strchr(header, '='))
    {
        snprintf(out, (size_t)out_size, "%s", header);
    }
}

static void fill_auth(HTTPSERVER *v, struct MHD_Connection *connection, TOKENAUTH *auth)
{
    const char *apitoken = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "Api-Token");
    char sessionid[128];
    extract_sessionid(connection, sessionid, (int)sizeof(sessionid));
    const union MHD_ConnectionInfo *info = MHD_get_connection_info(connection, MHD_CONNECTION_INFO_CLIENT_ADDRESS);
    char ip[64] = "";
    if (info && info->client_addr)
    {
        const struct sockaddr *addr = info->client_addr;
        if (addr->sa_family == AF_INET)
        {
            const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
            unsigned char *bytes = (unsigned char *)&in->sin_addr.s_addr;
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
        }
    }
    JSONRPC_FILLAUTH(v->jsonrpc, auth, apitoken, sessionid, ip);
}

/* /v1/worlds/{id}/map[/...] -> world id and tail, or 0 */
static long long parse_world_url(const char *url, const char **tail)
{
    const char *prefix = "/v1/worlds/";
    size_t prefixlen = strlen(prefix);
    if (strncmp(url, prefix, prefixlen) != 0) return 0;
    char *end = NULL;
    long long id = strtoll(url + prefixlen, &end, 10);
    if (id <= 0 || !end || *end != '/') return 0;
    *tail = end;
    return id;
}

static void handle_map(HTTPSERVER *v, struct MHD_Connection *connection,
                       const char *method, const char *url, const char *body)
{
    const char *tail = NULL;
    long long worldid = parse_world_url(url, &tail);
    TOKENAUTH auth;
    fill_auth(v, connection, &auth);
    MAPREQUEST request;
    memset(&request, 0, sizeof(request));
    request.auth = &auth;
    request.worldid = worldid;
    request.ifmatch = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "If-Match");
    request.ifnonematch = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "If-None-Match");
    request.body = body;
    const char *versiontext = MHD_lookup_connection_value(connection, MHD_GET_ARGUMENT_KIND, "version");
    if (versiontext) request.version = strtoll(versiontext, NULL, 10);

    if (strcmp(tail, "/map") == 0 && strcmp(method, "GET") == 0) MAP_GETMETA(v->map, &request);
    else if (strcmp(tail, "/map/geometry") == 0 && strcmp(method, "GET") == 0) MAP_GETGEOMETRY(v->map, &request);
    else if (strcmp(tail, "/map/draft") == 0 && strcmp(method, "GET") == 0) MAP_GETDRAFT(v->map, &request);
    else if (strcmp(tail, "/map/draft") == 0 && strcmp(method, "PUT") == 0) MAP_PUTDRAFT(v->map, &request);
    else if (strcmp(tail, "/map/publish") == 0 && strcmp(method, "POST") == 0) MAP_PUBLISH(v->map, &request);
    else if (strcmp(tail, "/map/rollback") == 0 && strcmp(method, "POST") == 0) MAP_ROLLBACK(v->map, &request);
    else
    {
        respond(connection, 404, "application/json", "{\"code\":404,\"message\":\"unknown map route\"}", NULL, NULL);
        return;
    }
    respond(connection, request.httpstatus, "application/json",
            request.outbody ? request.outbody : "", request.etag, NULL);
    free(request.outbody);
    free(request.etag);
}

static void url_decode(char *text)
{
    char *read = text;
    char *write = text;
    while (*read)
    {
        if (*read == '%' && read[1] && read[2])
        {
            char hex[3] = {read[1], read[2], '\0'};
            *write++ = (char)strtol(hex, NULL, 16);
            read += 3;
        }
        else if (*read == '+')
        {
            *write++ = ' ';
            read++;
        }
        else
        {
            *write++ = *read++;
        }
    }
    *write = '\0';
}

static void handle_webhook(HTTPSERVER *v, struct MHD_Connection *connection, const char *body)
{
    /* Mollie posts form data: id=<paymentid> */
    char paymentid[160] = "";
    if (body)
    {
        const char *idpart = strstr(body, "id=");
        if (idpart)
        {
            snprintf(paymentid, sizeof(paymentid), "%s", idpart + 3);
            char *amp = strchr(paymentid, '&');
            if (amp) *amp = '\0';
            url_decode(paymentid);
        }
    }
    int status = 200;
    char *outbody = NULL;
    CREDITS_WEBHOOK(v->credits, paymentid, &status, &outbody);
    respond(connection, status, "text/plain", outbody ? outbody : "", NULL, NULL);
    free(outbody);
}

static enum MHD_Result answer(void *cls, struct MHD_Connection *connection,
                              const char *url, const char *method,
                              const char *version, const char *upload_data,
                              size_t *upload_data_size, void **con_cls)
{
    (void)version;
    HTTPSERVER *v = (HTTPSERVER *)cls;
    if (*con_cls == NULL)
    {
        BODYBUF *buf = (BODYBUF *)calloc(1, sizeof(BODYBUF));
        *con_cls = buf;
        return MHD_YES;
    }
    BODYBUF *buf = (BODYBUF *)*con_cls;
    if (*upload_data_size > 0)
    {
        body_append(buf, upload_data, *upload_data_size);
        *upload_data_size = 0;
        return MHD_YES;
    }
    const char *body = buf->data ? buf->data : "";

    enum MHD_Result rc = MHD_YES;
    if (strcmp(method, "POST") == 0 &&
        (strcmp(url, "/appapi/v2") == 0 || strcmp(url, "/appapi/v2/") == 0 || strcmp(url, "/rpc") == 0))
    {
        const char *apitoken = MHD_lookup_connection_value(connection, MHD_HEADER_KIND, "Api-Token");
        char sessionid[128];
        extract_sessionid(connection, sessionid, (int)sizeof(sessionid));
        const union MHD_ConnectionInfo *info = MHD_get_connection_info(connection, MHD_CONNECTION_INFO_CLIENT_ADDRESS);
        char ip[64] = "";
        if (info && info->client_addr && info->client_addr->sa_family == AF_INET)
        {
            const struct sockaddr_in *in = (const struct sockaddr_in *)info->client_addr;
            unsigned char *bytes = (unsigned char *)&in->sin_addr.s_addr;
            snprintf(ip, sizeof(ip), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
        }
        char *setcookie = NULL;
        char *out = JSONRPC_HANDLE(v->jsonrpc, body, apitoken, sessionid, ip, &setcookie);
        rc = respond(connection, 200, "application/json", out, NULL, setcookie);
        free(out);
        free(setcookie);
    }
    else if (strcmp(method, "POST") == 0 && strcmp(url, "/webhooks/mollie") == 0)
    {
        handle_webhook(v, connection, body);
    }
    else if (strncmp(url, "/v1/worlds/", 11) == 0)
    {
        handle_map(v, connection, method, url, body);
    }
    else if (strcmp(method, "GET") == 0 && strcmp(url, "/") == 0)
    {
        rc = respond(connection, 200, "application/json",
                     "{\"name\":\"yvonta-api\",\"version\":\"1.0\"}", NULL, NULL);
    }
    else if (strcmp(method, "GET") == 0 && strncmp(url, "/testpay/", 9) == 0)
    {
        rc = respond(connection, 200, "text/html",
                     "<html><body><h1>Yvonta test payment</h1><p>Mollie test mode: "
                     "this payment counts as paid when the webhook is called.</p></body></html>",
                     NULL, NULL);
    }
    else
    {
        rc = respond(connection, 404, "application/json",
                     "{\"code\":404,\"message\":\"not found\"}", NULL, NULL);
    }
    return rc;
}

static void request_completed(void *cls, struct MHD_Connection *connection,
                              void **con_cls, enum MHD_RequestTerminationCode toe)
{
    (void)cls;
    (void)connection;
    (void)toe;
    BODYBUF *buf = (BODYBUF *)*con_cls;
    if (buf)
    {
        free(buf->data);
        free(buf);
        *con_cls = NULL;
    }
}

HTTPSERVER *HTTPSERVER_CREATE(CONFIG *config, JSONRPC *jsonrpc, MAP *map, CREDITS *credits)
{
    HTTPSERVER *v = (HTTPSERVER *)calloc(1, sizeof(HTTPSERVER));
    if (!v) return NULL;
    v->config = config;
    v->jsonrpc = jsonrpc;
    v->map = map;
    v->credits = credits;
    return v;
}

void HTTPSERVER_DESTROY(HTTPSERVER *v)
{
    if (!v) return;
    HTTPSERVER_STOP(v);
    free(v);
}

int HTTPSERVER_START(HTTPSERVER *v)
{
    struct MHD_Daemon *daemon = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_THREAD_PER_CONNECTION | MHD_USE_ERROR_LOG,
        (uint16_t)v->config->port, NULL, NULL, &answer, v,
        MHD_OPTION_NOTIFY_COMPLETED, &request_completed, NULL,
        MHD_OPTION_END);
    if (!daemon) return -1;
    v->daemon = daemon;
    E("httpserver: listening on port %d", v->config->port);
    return 0;
}

void HTTPSERVER_STOP(HTTPSERVER *v)
{
    if (v && v->daemon)
    {
        MHD_stop_daemon((struct MHD_Daemon *)v->daemon);
        v->daemon = NULL;
    }
}
