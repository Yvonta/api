#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, int dst_size, const char *src)
{
    if (!dst || dst_size <= 0) return;
    if (!src) src = "";
    snprintf(dst, (size_t)dst_size, "%s", src);
}

static void set_str(char *dst, int dst_size, const char *value)
{
    if (value && *value) copy_str(dst, dst_size, value);
}

static void set_int(int *dst, const char *value)
{
    if (value && *value) *dst = atoi(value);
}

static void set_ll(long long *dst, const char *value)
{
    if (value && *value) *dst = strtoll(value, NULL, 10);
}

static void apply(CONFIG *v, const char *key, const char *value)
{
    if (!key || !value) return;
    if (strcmp(key, "port") == 0) set_int(&v->port, value);
    else if (strcmp(key, "dbhost") == 0) set_str(v->dbhost, (int)sizeof(v->dbhost), value);
    else if (strcmp(key, "dbport") == 0) set_int(&v->dbport, value);
    else if (strcmp(key, "dbuser") == 0) set_str(v->dbuser, (int)sizeof(v->dbuser), value);
    else if (strcmp(key, "dbpass") == 0) set_str(v->dbpass, (int)sizeof(v->dbpass), value);
    else if (strcmp(key, "dbname") == 0) set_str(v->dbname, (int)sizeof(v->dbname), value);
    else if (strcmp(key, "dbpool") == 0) set_int(&v->dbpool, value);
    else if (strcmp(key, "mollieapikey") == 0) set_str(v->mollieapikey, (int)sizeof(v->mollieapikey), value);
    else if (strcmp(key, "publicbaseurl") == 0) set_str(v->publicbaseurl, (int)sizeof(v->publicbaseurl), value);
    else if (strcmp(key, "mollietestmode") == 0) set_int(&v->mollietestmode, value);
    else if (strcmp(key, "sandboxgrant") == 0) set_ll(&v->sandboxgrant, value);
    else if (strcmp(key, "maxunitsperreport") == 0) set_ll(&v->maxunitsperreport, value);
    else if (strcmp(key, "allowmaintainerregister") == 0) set_int(&v->allowmaintainerregister, value);
    else if (strncmp(key, "pack.", 5) == 0)
    {
        /* pack.<name> = <credits> */
        if (v->packcount < CONFIG_MAX_PACKS)
        {
            CONFIG_PACK *pack = &v->packs[v->packcount];
            copy_str(pack->name, (int)sizeof(pack->name), key + 5);
            pack->credits = strtoll(value, NULL, 10);
            if (pack->credits > 0) v->packcount++;
        }
    }
    else if (strncmp(key, "price.", 6) == 0)
    {
        /* price.<stage> = <number>/<denom> credits per unit.
         * A stage that already has a price (the defaults, or
         * an earlier line) is REPLACED, not appended: a second
         * entry under the same stage name would never be
         * reached, because CONFIG_PRICEFOR returns the first
         * match - a config line that silently does nothing is
         * worse than one that errors. */
        char buffer[128];
        copy_str(buffer, (int)sizeof(buffer), value);
        char *slash = strchr(buffer, '/');
        long long number = strtoll(buffer, NULL, 10);
        long long denom = slash ? strtoll(slash + 1, NULL, 10) : 1;
        if (denom <= 0) denom = 1;
        CONFIG_PRICE *price = NULL;
        for (int i = 0; i < v->pricecount; i++)
        {
            if (strcmp(v->prices[i].stage, key + 6) == 0) price = &v->prices[i];
        }
        if (!price && v->pricecount < CONFIG_MAX_STAGES)
        {
            price = &v->prices[v->pricecount];
            copy_str(price->stage, (int)sizeof(price->stage), key + 6);
            v->pricecount++;
        }
        if (price)
        {
            price->pricenumber = number;
            price->pricedenom = denom;
        }
    }
}

static void apply_env(CONFIG *v, const char *key)
{
    char envname[64];
    snprintf(envname, sizeof(envname), "YVONTA_%s", key);
    for (char *p = envname; *p; p++)
    {
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    const char *value = getenv(envname);
    if (value && *value) apply(v, key, value);
}

CONFIG *CONFIG_CREATE(const char *path)
{
    CONFIG *v = (CONFIG *)calloc(1, sizeof(CONFIG));
    if (!v) return NULL;

    /* defaults */
    v->port = 8080;
    copy_str(v->dbhost, (int)sizeof(v->dbhost), "127.0.0.1");
    v->dbport = 3306;
    copy_str(v->dbuser, (int)sizeof(v->dbuser), "yvontaapi");
    copy_str(v->dbname, (int)sizeof(v->dbname), "yvontaapi");
    v->dbpool = 8;
    copy_str(v->publicbaseurl, (int)sizeof(v->publicbaseurl), "https://yvonta.net");
    v->mollietestmode = 0;
    v->sandboxgrant = 1000;
    v->maxunitsperreport = 10000000;
    v->allowmaintainerregister = 0;

    /* default packs: 1 credit = 1 eurocent, so price = credits */
    const char *packnames[3] = {"small", "medium", "large"};
    long long packcredits[3] = {1000, 5500, 12000};
    for (int i = 0; i < 3; i++)
    {
        copy_str(v->packs[i].name, (int)sizeof(v->packs[i].name), packnames[i]);
        v->packs[i].credits = packcredits[i];
    }
    v->packcount = 3;

    /* default placeholder prices (Dirk fills in, design 8.3);
     * embedding defaults to free - its own tariff line exists
     * (Brains design v2 decision 5), Dirk prices it in config */
    const char *stages[8] = {"stt", "llm", "tts", "voiceclone", "avatar", "hosting", "other", "embedding"};
    long long numbers[8] = {1, 1, 1, 500, 0, 0, 1, 0};
    long long denoms[8] = {10, 100, 100, 1, 1, 1, 100, 1};
    for (int i = 0; i < 8; i++)
    {
        copy_str(v->prices[i].stage, (int)sizeof(v->prices[i].stage), stages[i]);
        v->prices[i].pricenumber = numbers[i];
        v->prices[i].pricedenom = denoms[i];
    }
    v->pricecount = 8;

    /* config file: key=value lines, # starts a comment */
    if (path)
    {
        FILE *file = fopen(path, "r");
        if (file)
        {
            char line[1024];
            while (fgets(line, (int)sizeof(line), file))
            {
                char *hash = strchr(line, '#');
                if (hash) *hash = '\0';
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = '\0';
                char *key = line;
                char *value = eq + 1;
                while (*key == ' ' || *key == '\t') key++;
                char *end = key + strlen(key);
                while (end > key && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
                while (*value == ' ' || *value == '\t') value++;
                end = value + strlen(value);
                while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
                apply(v, key, value);
            }
            fclose(file);
        }
    }

    /* environment wins over the file */
    const char *keys[] = {"port", "dbhost", "dbport", "dbuser", "dbpass",
                          "dbname", "dbpool", "mollieapikey", "publicbaseurl",
                          "mollietestmode", "sandboxgrant", "maxunitsperreport",
                          "allowmaintainerregister", NULL};
    for (int i = 0; keys[i]; i++) apply_env(v, keys[i]);

    return v;
}

void CONFIG_DESTROY(CONFIG *v)
{
    if (!v) return;
    /* do not leave secrets behind in freed memory longer than needed */
    memset(v->dbpass, 0, sizeof(v->dbpass));
    memset(v->mollieapikey, 0, sizeof(v->mollieapikey));
    free(v);
}

CONFIG_PACK *CONFIG_FINDPACK(CONFIG *v, const char *name)
{
    if (!v || !name) return NULL;
    for (int i = 0; i < v->packcount; i++)
    {
        if (strcmp(v->packs[i].name, name) == 0) return &v->packs[i];
    }
    return NULL;
}

long long CONFIG_PRICEFOR(CONFIG *v, const char *stage, long long units)
{
    if (!v || !stage) return -1;
    if (units <= 0) return 0;
    for (int i = 0; i < v->pricecount; i++)
    {
        if (strcmp(v->prices[i].stage, stage) == 0)
        {
            if (v->prices[i].pricenumber <= 0) return 0;
            long long credits = (units * v->prices[i].pricenumber + v->prices[i].pricedenom - 1) / v->prices[i].pricedenom;
            if (credits < 1) credits = 1;
            return credits;
        }
    }
    return -1;
}
