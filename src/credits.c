#include "credits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

static const char *pstr(cJSON *params, const char *name)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item || !cJSON_IsString(item)) return NULL;
    return item->valuestring;
}

static long long pll(cJSON *params, const char *name, long long fallback)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(params, name);
    if (!item) return fallback;
    if (cJSON_IsNumber(item)) return (long long)item->valuedouble;
    if (cJSON_IsString(item)) return strtoll(item->valuestring, NULL, 10);
    return fallback;
}

static int fail(char *message, int message_size, int code, const char *text)
{
    snprintf(message, (size_t)message_size, "%s", text);
    return code;
}

CREDITS *CREDITS_CREATE(DATABASE *db, CONFIG *config, UTIL *util, MOLLIE *mollie)
{
    CREDITS *v = (CREDITS *)calloc(1, sizeof(CREDITS));
    if (!v) return NULL;
    v->db = db;
    v->config = config;
    v->util = util;
    v->mollie = mollie;
    return v;
}

void CREDITS_DESTROY(CREDITS *v)
{
    free(v);
}

static int require_maintainer(CREDITS *v, TOKENAUTH *auth, char *message, int message_size)
{
    (void)v;
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    if (auth->sessionuserid == 0) return fail(message, message_size, 1401, "login session required");
    if (strcmp(auth->sessiontype, "maintainer") != 0) return fail(message, message_size, 1403, "maintainer session required");
    if (auth->sessionuserid != auth->maintainerid) return fail(message, message_size, 1403, "session and Api-Token scope do not match");
    return 0;
}

/* ------------------------------------------------------------------ */
/* buying                                                              */
/* ------------------------------------------------------------------ */

int CREDITS_PURCHASECREATE(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_maintainer(v, auth, message, message_size);
    if (check) return check;
    const char *packname = pstr(params, "pack");
    if (!packname) return fail(message, message_size, 1001, "pack required");
    CONFIG_PACK *pack = CONFIG_FINDPACK(v->config, packname);
    if (!pack) return fail(message, message_size, 1404, "unknown credit pack");
    long long credits = pack->credits;
    long long amountcents = credits; /* 1 credit = 1 eurocent */
    /* NL VAT 21% is included in the price */
    long long vatcents = amountcents - (long long)((double)amountcents / 1.21 + 0.5);

    char nonce[33];
    if (UTIL_RANDOMHEX(v->util, nonce, 16) != 0) return fail(message, message_size, 1500, "random source failed");
    char tempid[160];
    snprintf(tempid, sizeof(tempid), "pending-%s", nonce);

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    char creditstext[32];
    char amounttext[32];
    char vattext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    snprintf(creditstext, sizeof(creditstext), "%lld", credits);
    snprintf(amounttext, sizeof(amounttext), "%lld", amountcents);
    snprintf(vattext, sizeof(vattext), "%lld", vatcents);
    const char *iparams[5] = {maintainertext, tempid, creditstext, amounttext, vattext};
    int rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO purchases (userid, provider, providerpaymentid, status, credits, amountcents, vatcents) "
        "VALUES (?, 'mollie', ?, 'pending', ?, ?, ?)",
        5, iparams, NULL);
    if (rc != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not create purchase");
    }
    long long purchaseid = DATABASE_LASTINSERT(v->db, conn);
    DATABASE_RELEASE(v->db, conn);

    char metadata[32];
    snprintf(metadata, sizeof(metadata), "%lld", purchaseid);
    char description[128];
    snprintf(description, sizeof(description), "Yvonta credits pack %s (%lld credits)", packname, credits);
    char paymentid[160] = "";
    char checkouturl[1024] = "";
    if (MOLLIE_CREATEPAYMENT(v->mollie, amountcents, description, metadata,
                             paymentid, (int)sizeof(paymentid),
                             checkouturl, (int)sizeof(checkouturl)) != 0)
    {
        conn = DATABASE_ACQUIRE(v->db);
        char purchasetext[32];
        snprintf(purchasetext, sizeof(purchasetext), "%lld", purchaseid);
        const char *uparams[1] = {purchasetext};
        DATABASE_EXEC(v->db, conn, "UPDATE purchases SET status = 'failed' WHERE id = ?", 1, uparams, NULL);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1502, "payment provider could not create the payment");
    }

    conn = DATABASE_ACQUIRE(v->db);
    char purchasetext[32];
    snprintf(purchasetext, sizeof(purchasetext), "%lld", purchaseid);
    const char *uparams[2] = {paymentid, purchasetext};
    DATABASE_EXEC(v->db, conn, "UPDATE purchases SET providerpaymentid = ? WHERE id = ?", 2, uparams, NULL);
    DATABASE_RELEASE(v->db, conn);

    E("credits: purchase %lld created for maintainer %lld (%lld credits)", purchaseid, auth->maintainerid, credits);
    *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(*data, "purchaseid", (double)purchaseid);
    cJSON_AddStringToObject(*data, "pack", packname);
    cJSON_AddNumberToObject(*data, "credits", (double)credits);
    cJSON_AddNumberToObject(*data, "amountcents", (double)amountcents);
    cJSON_AddStringToObject(*data, "paymentid", paymentid);
    cJSON_AddStringToObject(*data, "checkouturl", checkouturl);
    cJSON_AddStringToObject(*data, "status", "pending");
    return 0;
}

int CREDITS_PURCHASELIST(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_maintainer(v, auth, message, message_size);
    if (check) return check;
    long long limit = pll(params, "limit", 50);
    if (limit < 1) limit = 1;
    if (limit > 500) limit = 500;
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    char limittext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    snprintf(limittext, sizeof(limittext), "%lld", limit);
    const char *iparams[2] = {maintainertext, limittext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, provider, providerpaymentid, status, credits, amountcents, vatcents, "
        "DATE_FORMAT(createdat, '%Y-%m-%d %H:%i:%s'), DATE_FORMAT(paidat, '%Y-%m-%d %H:%i:%s') "
        "FROM purchases WHERE userid = ? ORDER BY id DESC LIMIT ?",
        2, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    const char *names[9] = {"purchaseid", "provider", "paymentid", "status", "credits",
                            "amountcents", "vatcents", "createdat", "paidat"};
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "purchases");
    for (int r = 0; r < rows->rows; r++)
    {
        cJSON *row = cJSON_CreateObject();
        for (int c = 0; c < 9; c++)
        {
            const char *cell = rows->cells[r][c];
            if (!cell) cJSON_AddNullToObject(row, names[c]);
            else if (c == 0 || c == 4 || c == 5 || c == 6) cJSON_AddNumberToObject(row, names[c], strtod(cell, NULL));
            else cJSON_AddStringToObject(row, names[c], cell);
        }
        cJSON_AddItemToArray(list, row);
    }
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

int CREDITS_LEDGERLIST(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    int check = require_maintainer(v, auth, message, message_size);
    if (check) return check;
    long long limit = pll(params, "limit", 50);
    if (limit < 1) limit = 1;
    if (limit > 500) limit = 500;
    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    char maintainertext[32];
    char limittext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    snprintf(limittext, sizeof(limittext), "%lld", limit);
    const char *iparams[2] = {maintainertext, limittext};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, kind, credits, balanceafter, IFNULL(apitokenid, 0), IFNULL(cloneid, 0), "
        "IFNULL(stage, ''), IFNULL(route, ''), IFNULL(units, 0), IFNULL(requestid, ''), "
        "IFNULL(purchaseid, 0), IFNULL(note, ''), DATE_FORMAT(createdat, '%Y-%m-%d %H:%i:%s') "
        "FROM creditledger WHERE userid = ? ORDER BY id DESC LIMIT ?",
        2, iparams, NULL);
    DATABASE_RELEASE(v->db, conn);
    if (!rows) return fail(message, message_size, 1500, "database error");
    const char *names[13] = {"ledgerid", "kind", "credits", "balanceafter", "apitokenid",
                             "cloneid", "stage", "route", "units", "requestid",
                             "purchaseid", "note", "createdat"};
    *data = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(*data, "ledger");
    for (int r = 0; r < rows->rows; r++)
    {
        cJSON *row = cJSON_CreateObject();
        for (int c = 0; c < 13; c++)
        {
            const char *cell = rows->cells[r][c];
            if (!cell) cJSON_AddNullToObject(row, names[c]);
            else if (c == 0 || c == 2 || c == 3 || c == 4 || c == 5 || c == 8 || c == 10)
                cJSON_AddNumberToObject(row, names[c], strtod(cell, NULL));
            else cJSON_AddStringToObject(row, names[c], cell);
        }
        cJSON_AddItemToArray(list, row);
    }
    DATABASE_ROWSFREE(v->db, rows);
    return 0;
}

/* ------------------------------------------------------------------ */
/* spending: the usage report                                          */
/* ------------------------------------------------------------------ */

static int stage_ok(const char *stage)
{
    /* embedding is Brains-only (design v2 decision 5: its own
     * tariff, never folded into llm; Axon never reports it) */
    const char *stages[8] = {"stt", "llm", "tts", "voiceclone", "avatar", "hosting", "other", "embedding"};
    for (int i = 0; i < 8; i++) if (strcmp(stage, stages[i]) == 0) return 1;
    return 0;
}

int CREDITS_USAGEREPORT(CREDITS *v, TOKENAUTH *auth, cJSON *params, cJSON **data, char *message, int message_size)
{
    if (auth->apitokenid == 0) return fail(message, message_size, 1401, "missing or invalid Api-Token");
    const char *userid = pstr(params, "userid");
    const char *requestid = pstr(params, "requestid");
    const char *stage = pstr(params, "stage");
    const char *route = pstr(params, "route");
    const char *reportedat = pstr(params, "reportedat");
    long long units = pll(params, "units", -1);
    long long cloneidparam = pll(params, "cloneid", 0);
    if (!userid) return fail(message, message_size, 1001, "userid (reporter login token) required");
    if (!requestid || !*requestid || strlen(requestid) > 64) return fail(message, message_size, 1001, "requestid required (max 64 chars)");
    if (!stage || !stage_ok(stage)) return fail(message, message_size, 1001, "unknown stage");
    if (!route || (strcmp(route, "cortex") != 0 && strcmp(route, "cloud") != 0))
        return fail(message, message_size, 1001, "route must be cortex or cloud");
    if (units < 0 || units > v->config->maxunitsperreport)
        return fail(message, message_size, 1001, "units out of range");

    long long price = CONFIG_PRICEFOR(v->config, stage, units);
    if (price < 0) return fail(message, message_size, 1001, "no price configured for stage");

    char hash[65];
    UTIL_SHA256HEX(v->util, userid, hash);
    MYSQL *conn = DATABASE_ACQUIRE(v->db);

    /* the reporter: a user or clone row under this Api-Token */
    char apitokenidtext[32];
    snprintf(apitokenidtext, sizeof(apitokenidtext), "%lld", auth->apitokenid);
    const char *rparams[2] = {apitokenidtext, hash};
    DATABASE_ROWS *reporter = DATABASE_SELECT(v->db, conn,
        "SELECT id, type, IFNULL(ownerid, 0) FROM users "
        "WHERE apitokenid = ? AND userhash = UNHEX(?) AND status = 'active' AND deletedat IS NULL "
        "AND userrevokedat IS NULL AND (userexpiresat IS NULL OR userexpiresat > NOW())",
        2, rparams, NULL);
    if (!reporter || reporter->rows == 0)
    {
        if (reporter) DATABASE_ROWSFREE(v->db, reporter);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1403, "reporter not found or not permitted");
    }
    long long reporterid = strtoll(reporter->cells[0][0], NULL, 10);
    const char *reportertype = reporter->cells[0][1];
    int reporterisclone = strcmp(reportertype, "clone") == 0;
    DATABASE_ROWSFREE(v->db, reporter);

    /* which clone spent it */
    long long cloneid = 0;
    if (reporterisclone) cloneid = reporterid;
    else if (cloneidparam > 0)
    {
        char cloneidtext[32];
        snprintf(cloneidtext, sizeof(cloneidtext), "%lld", cloneidparam);
        const char *cparams[1] = {cloneidtext};
        char owner[32] = "";
        if (DATABASE_CELL(v->db, conn,
                "SELECT IFNULL(ownerid, 0) FROM users WHERE id = ? AND type = 'clone' AND deletedat IS NULL",
                1, cparams, NULL, owner, (int)sizeof(owner)) != 0)
        {
            DATABASE_RELEASE(v->db, conn);
            return fail(message, message_size, 1404, "cloneid is not a clone");
        }
        if (strtoll(owner, NULL, 10) != auth->maintainerid)
        {
            DATABASE_RELEASE(v->db, conn);
            return fail(message, message_size, 1403, "clone does not belong to this maintainer");
        }
        cloneid = cloneidparam;
    }

    /* late reports: at most 24 hours old, at most 5 minutes of
     * clock skew into the future (decided 2026-12-14) */
    if (reportedat)
    {
        char diff[32];
        const char *dparams[1] = {reportedat};
        if (DATABASE_CELL(v->db, conn,
                "SELECT TIMESTAMPDIFF(SECOND, ?, NOW())",
                1, dparams, NULL, diff, (int)sizeof(diff)) != 0)
        {
            DATABASE_RELEASE(v->db, conn);
            return fail(message, message_size, 1001, "reportedat is not a valid datetime");
        }
        long long age = strtoll(diff, NULL, 10);
        if (age > 24 * 3600 || age < -300)
        {
            DATABASE_RELEASE(v->db, conn);
            return fail(message, message_size, 1001, "reportedat is outside the 24 hour window");
        }
    }

    char maintainertext[32];
    snprintf(maintainertext, sizeof(maintainertext), "%lld", auth->maintainerid);
    char unitstext[32];
    char cloneidtext[32];
    snprintf(unitstext, sizeof(unitstext), "%lld", units);
    snprintf(cloneidtext, sizeof(cloneidtext), "%lld", cloneid);

    DATABASE_BEGIN(v->db, conn);
    /* the lock comes FIRST, before the idempotency insert
     * (race found by the Brains step-4 suite, 2026-12-20):
     * the insert takes a foreign-key share lock on this same
     * maintainer row, so insert-then-lock let two concurrent
     * reports deadlock on the share-to-exclusive upgrade -
     * and the deadlock victim's failed balance read was
     * ignored, so it went on with a phantom balance of 0 and
     * wrote 0 back, zeroing the maintainer. Locked first,
     * concurrent reports for one maintainer queue here, the
     * idempotency insert below sits inside the same lock (two
     * simultaneous reports with one requestid also resolve to
     * exactly one debit), and the unique key on
     * usagereports.requestid (schema uqrequestid) stays the
     * backstop. A failed lock read aborts the report: the
     * balance is never guessed. */
    const char *bparams[1] = {maintainertext};
    char balancetext[32] = "0";
    if (DATABASE_CELL(v->db, conn,
            "SELECT balancecredits FROM users WHERE id = ? AND type = 'maintainer' FOR UPDATE",
            1, bparams, NULL, balancetext, (int)sizeof(balancetext)) != 0)
    {
        DATABASE_ROLLBACK(v->db, conn);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not lock the maintainer balance");
    }
    long long balance = strtoll(balancetext, NULL, 10);
    /* the debit, capped so the balance never goes negative */
    long long charged = price < balance ? price : balance;
    long long newbalance = balance - charged;
    char chargedtext[32];
    char newbalancetext[32];
    snprintf(chargedtext, sizeof(chargedtext), "%lld", charged);
    snprintf(newbalancetext, sizeof(newbalancetext), "%lld", newbalance);
    /* idempotency gate: the unique requestid (datamodel 4.3) */
    const char *iparams[9] = {requestid, maintainertext, apitokenidtext,
                              cloneidtext, stage, route, unitstext,
                              "0", reportedat};
    int isnull[9] = {0, 0, 0, cloneid > 0 ? 0 : 1, 0, 0, 0, 0, reportedat ? 0 : 1};
    const char *sql =
        "INSERT INTO usagereports (requestid, maintainerid, apitokenid, cloneid, stage, route, units, creditscharged, reportedat) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, IFNULL(?, NOW()))";
    int rc = DATABASE_EXEC(v->db, conn, sql, 9, iparams, isnull);
    if (rc == 1062)
    {
        DATABASE_ROLLBACK(v->db, conn);
        const char *eparams[1] = {requestid};
        char charged[32] = "0";
        DATABASE_CELL(v->db, conn, "SELECT creditscharged FROM usagereports WHERE requestid = ?",
                      1, eparams, NULL, charged, (int)sizeof(charged));
        char balance[32] = "0";
        const char *bparams[1] = {maintainertext};
        DATABASE_CELL(v->db, conn, "SELECT balancecredits FROM users WHERE id = ?",
                      1, bparams, NULL, balance, (int)sizeof(balance));
        DATABASE_RELEASE(v->db, conn);
        *data = cJSON_CreateObject();
        cJSON_AddStringToObject(*data, "requestid", requestid);
        cJSON_AddBoolToObject(*data, "duplicate", 1);
        cJSON_AddNumberToObject(*data, "creditscharged", strtod(charged, NULL));
        cJSON_AddNumberToObject(*data, "balance", strtod(balance, NULL));
        return 0;
    }
    if (rc != 0)
    {
        DATABASE_ROLLBACK(v->db, conn);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not record usage report");
    }

    /* one atomic in-place debit under the row lock: the
     * database subtracts, no computed balance is written back */
    rc = DATABASE_EXEC(v->db, conn,
        "UPDATE users SET balancecredits = balancecredits - ? WHERE id = ? AND type = 'maintainer'",
        2, (const char *[]){chargedtext, maintainertext}, NULL);
    if (rc == 0)
    {
        rc = DATABASE_EXEC(v->db, conn,
            "UPDATE usagereports SET creditscharged = ? WHERE requestid = ?",
            2, (const char *[]){chargedtext, requestid}, NULL);
    }
    if (rc != 0)
    {
        DATABASE_ROLLBACK(v->db, conn);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not debit the balance");
    }
    const char *lparams[10] = {maintainertext, chargedtext, newbalancetext, apitokenidtext,
                               cloneidtext, stage, route, unitstext, requestid, NULL};
    int lisnull[10] = {0, 0, 0, 0, cloneid > 0 ? 0 : 1, 0, 0, 0, 0, 1};
    rc = DATABASE_EXEC(v->db, conn,
        "INSERT INTO creditledger (userid, kind, credits, balanceafter, apitokenid, cloneid, stage, route, units, requestid) "
        "VALUES (?, 'debit', -?, ?, ?, ?, ?, ?, ?, ?)",
        9, lparams, lisnull);
    if (rc != 0)
    {
        DATABASE_ROLLBACK(v->db, conn);
        DATABASE_RELEASE(v->db, conn);
        return fail(message, message_size, 1500, "could not write the ledger row");
    }
    DATABASE_COMMIT(v->db, conn);
    DATABASE_RELEASE(v->db, conn);

    E("credits: usage %s stage=%s units=%lld charged=%lld maintainer=%lld",
      requestid, stage, units, charged, auth->maintainerid);
    *data = cJSON_CreateObject();
    cJSON_AddStringToObject(*data, "requestid", requestid);
    cJSON_AddBoolToObject(*data, "duplicate", 0);
    cJSON_AddNumberToObject(*data, "creditscharged", (double)charged);
    cJSON_AddNumberToObject(*data, "balance", (double)newbalance);
    if (charged < price) cJSON_AddBoolToObject(*data, "insufficientcredits", 1);
    return 0;
}

/* ------------------------------------------------------------------ */
/* the Mollie webhook                                                  */
/* ------------------------------------------------------------------ */

void CREDITS_WEBHOOK(CREDITS *v, const char *paymentid, int *httpstatus, char **outbody)
{
    *httpstatus = 200;
    *outbody = strdup("ok");
    if (!paymentid || !*paymentid) return;

    MYSQL *conn = DATABASE_ACQUIRE(v->db);
    const char *pparams[1] = {paymentid};
    DATABASE_ROWS *rows = DATABASE_SELECT(v->db, conn,
        "SELECT id, userid, status, credits FROM purchases WHERE provider = 'mollie' AND providerpaymentid = ?",
        1, pparams, NULL);
    if (!rows || rows->rows == 0)
    {
        if (rows) DATABASE_ROWSFREE(v->db, rows);
        DATABASE_RELEASE(v->db, conn);
        E("credits: webhook for unknown payment, ignored");
        return;
    }
    long long purchaseid = strtoll(rows->cells[0][0], NULL, 10);
    long long maintainerid = strtoll(rows->cells[0][1], NULL, 10);
    char statuscopy[32];
    snprintf(statuscopy, sizeof(statuscopy), "%s", rows->cells[0][2]);
    long long credits = strtoll(rows->cells[0][3], NULL, 10);
    DATABASE_ROWSFREE(v->db, rows);

    /* verify with Mollie - never trust the webhook body itself */
    char molliestatus[64] = "";
    char *rawjson = NULL;
    if (MOLLIE_GETPAYMENT(v->mollie, paymentid, molliestatus, (int)sizeof(molliestatus), &rawjson) != 0)
    {
        DATABASE_RELEASE(v->db, conn);
        free(rawjson);
        *httpstatus = 502;
        free(*outbody);
        *outbody = strdup("could not verify payment");
        return;
    }

    char purchasetext[32];
    snprintf(purchasetext, sizeof(purchasetext), "%lld", purchaseid);
    if (rawjson)
    {
        const char *wparams[2] = {rawjson, purchasetext};
        DATABASE_EXEC(v->db, conn, "UPDATE purchases SET webhookpayload = ? WHERE id = ?", 2, wparams, NULL);
        free(rawjson);
    }

    if (strcmp(molliestatus, "paid") == 0 && strcmp(statuscopy, "paid") != 0)
    {
        /* credit the balance in one transaction with the ledger
         * row (datamodel 3.6); the status flip inside the
         * transaction makes a replayed webhook a no-op */
        char maintainertext[32];
        snprintf(maintainertext, sizeof(maintainertext), "%lld", maintainerid);
        DATABASE_BEGIN(v->db, conn);
        const char *uparams[1] = {purchasetext};
        int rc = DATABASE_EXEC(v->db, conn,
            "UPDATE purchases SET status = 'paid', paidat = NOW() WHERE id = ? AND status != 'paid'",
            1, uparams, NULL);
        if (rc == 0 && DATABASE_AFFECTED(v->db, conn) > 0)
        {
            char creditstext[32];
            snprintf(creditstext, sizeof(creditstext), "%lld", credits);
            DATABASE_EXEC(v->db, conn,
                "UPDATE users SET balancecredits = balancecredits + ? WHERE id = ? AND type = 'maintainer'",
                2, (const char *[]){creditstext, maintainertext}, NULL);
            char balance[32] = "0";
            const char *bparams[1] = {maintainertext};
            DATABASE_CELL(v->db, conn, "SELECT balancecredits FROM users WHERE id = ?",
                          1, bparams, NULL, balance, (int)sizeof(balance));
            const char *lparams[5] = {maintainertext, creditstext, balance, purchasetext, "mollie purchase"};
            DATABASE_EXEC(v->db, conn,
                "INSERT INTO creditledger (userid, kind, credits, balanceafter, purchaseid, note) "
                "VALUES (?, 'purchase', ?, ?, ?, ?)",
                5, lparams, NULL);
            DATABASE_COMMIT(v->db, conn);
            E("credits: purchase %lld paid, %lld credits to maintainer %lld", purchaseid, credits, maintainerid);
        }
        else
        {
            DATABASE_ROLLBACK(v->db, conn);
        }
    }
    else if ((strcmp(molliestatus, "failed") == 0 || strcmp(molliestatus, "canceled") == 0 ||
              strcmp(molliestatus, "expired") == 0) && strcmp(statuscopy, "pending") == 0)
    {
        const char *uparams[1] = {purchasetext};
        DATABASE_EXEC(v->db, conn, "UPDATE purchases SET status = 'failed' WHERE id = ?", 1, uparams, NULL);
    }
    else if (strcmp(molliestatus, "refunded") == 0 || strcmp(molliestatus, "charged_back") == 0)
    {
        /* recorded for the books; no automatic clawback in v1 */
        const char *newstatus = strcmp(molliestatus, "refunded") == 0 ? "refunded" : "chargeback";
        const char *uparams[2] = {newstatus, purchasetext};
        DATABASE_EXEC(v->db, conn, "UPDATE purchases SET status = ? WHERE id = ?", 2, uparams, NULL);
        DATABASE_AUDIT(v->db, conn, "audit", maintainerid, -1, "purchasechargeback", NULL, NULL, NULL);
    }
    DATABASE_RELEASE(v->db, conn);
}
