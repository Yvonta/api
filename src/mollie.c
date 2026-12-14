#include "mollie.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>
#include <curl/curl.h>

#include "log.h"

typedef struct {
    char *text;
    size_t length;
} RESPONSE;

static size_t write_callback(void *ptr, size_t size, size_t nmemb, void *userdata)
{
    RESPONSE *response = (RESPONSE *)userdata;
    size_t add = size * nmemb;
    response->text = (char *)realloc(response->text, response->length + add + 1);
    memcpy(response->text + response->length, ptr, add);
    response->length += add;
    response->text[response->length] = '\0';
    return add;
}

/* One Mollie API call. method is "GET" or "POST"; body may be
 * NULL. Returns the HTTP status, body in response (caller
 * frees response->text). */
static long mollie_call(MOLLIE *v, const char *method, const char *url,
                        const char *body, RESPONSE *response)
{
    CURL *curl = curl_easy_init();
    if (!curl) return 0;
    response->text = NULL;
    response->length = 0;
    char auth[300];
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s", v->config->mollieapikey);
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, auth);
    headers = curl_slist_append(headers, "Content-Type: application/json");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    if (strcmp(method, "POST") == 0)
    {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
    }
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    else E("mollie: request failed: %s", curl_easy_strerror(rc));
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (!response->text) response->text = strdup("");
    return status;
}

MOLLIE *MOLLIE_CREATE(CONFIG *config)
{
    MOLLIE *v = (MOLLIE *)calloc(1, sizeof(MOLLIE));
    if (!v) return NULL;
    v->config = config;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    return v;
}

void MOLLIE_DESTROY(MOLLIE *v)
{
    free(v);
}

int MOLLIE_CREATEPAYMENT(MOLLIE *v, long long amountcents, const char *description,
                         const char *metadata, char *paymentid, int paymentid_size,
                         char *checkouturl, int checkouturl_size)
{
    if (v->config->mollietestmode)
    {
        v->counter++;
        snprintf(paymentid, (size_t)paymentid_size, "tr_test%lld", (long long)1000000 + v->counter);
        snprintf(checkouturl, (size_t)checkouturl_size, "%s/testpay/%s",
                 v->config->publicbaseurl, paymentid);
        E("mollie: TEST MODE payment %s for %lld cents", paymentid, amountcents);
        return 0;
    }
    if (!v->config->mollieapikey[0])
    {
        E("mollie: no api key configured");
        return -1;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *amount = cJSON_AddObjectToObject(root, "amount");
    cJSON_AddStringToObject(amount, "currency", "EUR");
    char value[32];
    snprintf(value, sizeof(value), "%lld.%02lld", amountcents / 100, amountcents % 100);
    cJSON_AddStringToObject(amount, "value", value);
    cJSON_AddStringToObject(root, "description", description ? description : "Yvonta credits");
    char redirect[600];
    char webhook[600];
    snprintf(redirect, sizeof(redirect), "%s/purchase/return", v->config->publicbaseurl);
    snprintf(webhook, sizeof(webhook), "%s/webhooks/mollie", v->config->publicbaseurl);
    cJSON_AddStringToObject(root, "redirectUrl", redirect);
    cJSON_AddStringToObject(root, "webhookUrl", webhook);
    cJSON_AddStringToObject(root, "metadata", metadata ? metadata : "");
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    RESPONSE response;
    long status = mollie_call(v, "POST", "https://api.mollie.com/v2/payments", body, &response);
    free(body);
    if (status != 201 && status != 200)
    {
        E("mollie: create payment answered HTTP %ld", status);
        free(response.text);
        return -1;
    }
    cJSON *payment = cJSON_Parse(response.text);
    free(response.text);
    if (!payment) return -1;
    cJSON *id = cJSON_GetObjectItemCaseSensitive(payment, "id");
    cJSON *links = cJSON_GetObjectItemCaseSensitive(payment, "_links");
    cJSON *checkout = links ? cJSON_GetObjectItemCaseSensitive(links, "checkout") : NULL;
    cJSON *href = checkout ? cJSON_GetObjectItemCaseSensitive(checkout, "href") : NULL;
    int ok = 0;
    if (id && cJSON_IsString(id) && href && cJSON_IsString(href))
    {
        snprintf(paymentid, (size_t)paymentid_size, "%s", id->valuestring);
        snprintf(checkouturl, (size_t)checkouturl_size, "%s", href->valuestring);
        ok = 1;
    }
    cJSON_Delete(payment);
    return ok ? 0 : -1;
}

int MOLLIE_GETPAYMENT(MOLLIE *v, const char *paymentid, char *statusout, int statusout_size,
                      char **rawjson)
{
    if (rawjson) *rawjson = NULL;
    if (v->config->mollietestmode && strncmp(paymentid, "tr_test", 7) == 0)
    {
        snprintf(statusout, (size_t)statusout_size, "paid");
        if (rawjson)
        {
            cJSON *root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "id", paymentid);
            cJSON_AddStringToObject(root, "status", "paid");
            cJSON_AddStringToObject(root, "mode", "test");
            *rawjson = cJSON_PrintUnformatted(root);
            cJSON_Delete(root);
        }
        return 0;
    }
    if (!v->config->mollieapikey[0]) return -1;
    char url[300];
    snprintf(url, sizeof(url), "https://api.mollie.com/v2/payments/%s", paymentid);
    RESPONSE response;
    long status = mollie_call(v, "GET", url, NULL, &response);
    if (status != 200)
    {
        E("mollie: get payment answered HTTP %ld", status);
        free(response.text);
        return -1;
    }
    cJSON *payment = cJSON_Parse(response.text);
    if (!payment)
    {
        free(response.text);
        return -1;
    }
    cJSON *statusitem = cJSON_GetObjectItemCaseSensitive(payment, "status");
    int ok = 0;
    if (statusitem && cJSON_IsString(statusitem))
    {
        snprintf(statusout, (size_t)statusout_size, "%s", statusitem->valuestring);
        ok = 1;
    }
    cJSON_Delete(payment);
    if (rawjson) *rawjson = response.text;
    else free(response.text);
    return ok ? 0 : -1;
}
