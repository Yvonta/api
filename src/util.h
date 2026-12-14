#pragma once

/*
 * util - hashing, random tokens and password hashing.
 *
 * Credentials at rest (datamodel rule 3): passwords with
 * Argon2id; Api-Tokens, userid login tokens and sessionids with
 * SHA-256, shown once at creation. Tokens carry 256 bits of
 * randomness (the design minimum is 128) and are hex strings,
 * so they fit the char[128] hello fields.
 */

typedef struct {
    int dummy;
} UTIL;

UTIL *UTIL_CREATE(void);
void UTIL_DESTROY(UTIL *v);

/* SHA-256 of a NUL-terminated string: out32 gets the raw digest,
 * outhex (65 bytes, may be NULL) the lowercase hex form. */
void UTIL_SHA256(UTIL *v, const char *text, unsigned char *out32, char *outhex);
void UTIL_SHA256HEX(UTIL *v, const char *text, char *outhex);

/* Fills out with 2*nbytes lowercase hex chars from the OS
 * random source. Returns 0 on success. */
int UTIL_RANDOMHEX(UTIL *v, char *out, int nbytes);

/* A fresh credential: 64 hex chars (256 bits) in out (65 bytes). */
int UTIL_TOKENNEW(UTIL *v, char *out);

/* Constant-time compare of two strings. 1 when equal. */
int UTIL_CONSTEQ(UTIL *v, const char *a, const char *b);

/* Argon2id password hashing, encoded form in out.
 * Returns 0 on success. */
int UTIL_PASSWORDHASH(UTIL *v, const char *password, char *out, int out_size);
/* 1 when the password matches the encoded hash. */
int UTIL_PASSWORDVERIFY(UTIL *v, const char *password, const char *encoded);

/* Lowercases a copy of src into dst (emails are stored lowercase). */
void UTIL_LOWER(UTIL *v, char *dst, int dst_size, const char *src);
