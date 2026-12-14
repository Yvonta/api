#include "util.h"

#include <ctype.h>
#include <string.h>
#include <stdlib.h>

#include <argon2.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

UTIL *UTIL_CREATE(void)
{
    return (UTIL *)calloc(1, sizeof(UTIL));
}

void UTIL_DESTROY(UTIL *v)
{
    free(v);
}

void UTIL_SHA256(UTIL *v, const char *text, unsigned char *out32, char *outhex)
{
    (void)v;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestlen = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    EVP_DigestUpdate(ctx, text, strlen(text));
    EVP_DigestFinal_ex(ctx, digest, &digestlen);
    EVP_MD_CTX_free(ctx);
    if (out32) memcpy(out32, digest, 32);
    if (outhex)
    {
        static const char hexdigits[] = "0123456789abcdef";
        for (int i = 0; i < 32; i++)
        {
            outhex[i * 2] = hexdigits[(digest[i] >> 4) & 0xf];
            outhex[i * 2 + 1] = hexdigits[digest[i] & 0xf];
        }
        outhex[64] = '\0';
    }
}

void UTIL_SHA256HEX(UTIL *v, const char *text, char *outhex)
{
    UTIL_SHA256(v, text, NULL, outhex);
}

int UTIL_RANDOMHEX(UTIL *v, char *out, int nbytes)
{
    (void)v;
    unsigned char buffer[64];
    if (nbytes <= 0 || nbytes > (int)sizeof(buffer)) return -1;
    if (RAND_bytes(buffer, nbytes) != 1) return -1;
    static const char hexdigits[] = "0123456789abcdef";
    for (int i = 0; i < nbytes; i++)
    {
        out[i * 2] = hexdigits[(buffer[i] >> 4) & 0xf];
        out[i * 2 + 1] = hexdigits[buffer[i] & 0xf];
    }
    out[nbytes * 2] = '\0';
    return 0;
}

int UTIL_TOKENNEW(UTIL *v, char *out)
{
    return UTIL_RANDOMHEX(v, out, 32);
}

int UTIL_CONSTEQ(UTIL *v, const char *a, const char *b)
{
    (void)v;
    if (!a || !b) return 0;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la != lb) return 0;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

int UTIL_PASSWORDHASH(UTIL *v, const char *password, char *out, int out_size)
{
    (void)v;
    unsigned char salt[16];
    if (RAND_bytes(salt, (int)sizeof(salt)) != 1) return -1;
    /* 64 MB, 3 passes, 4 lanes - interactive login cost */
    int rc = argon2id_hash_encoded(3, 65536, 4,
                                   password, strlen(password),
                                   salt, sizeof(salt), 32,
                                   out, (size_t)out_size);
    return rc == ARGON2_OK ? 0 : -1;
}

int UTIL_PASSWORDVERIFY(UTIL *v, const char *password, const char *encoded)
{
    (void)v;
    if (!password || !encoded) return 0;
    return argon2id_verify(encoded, password, strlen(password)) == ARGON2_OK;
}

void UTIL_LOWER(UTIL *v, char *dst, int dst_size, const char *src)
{
    (void)v;
    if (!dst || dst_size <= 0) return;
    if (!src) src = "";
    int i = 0;
    while (src[i] && i < dst_size - 1)
    {
        dst[i] = (char)tolower((unsigned char)src[i]);
        i++;
    }
    dst[i] = '\0';
}
