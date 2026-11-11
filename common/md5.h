/*
 * md5.h - small self-contained MD5 implementation (no OpenSSL needed).
 *
 * Written from the algorithm description in RFC 1321
 * (https://www.rfc-editor.org/rfc/rfc1321) and
 * https://en.wikipedia.org/wiki/MD5#Pseudocode
 *
 * Shared by the tracker and the peer so both compute checksums the same way.
 */
#ifndef MD5_H
#define MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[4];   /* A, B, C, D */
    uint64_t total_len;  /* total bytes hashed so far */
    uint8_t  buf[64];    /* partial 64-byte block */
    size_t   buf_len;    /* bytes currently in buf */
} md5_ctx;

void md5_init(md5_ctx *ctx);
void md5_update(md5_ctx *ctx, const void *data, size_t len);
void md5_final(md5_ctx *ctx, uint8_t digest[16]);

/* Convenience helpers: write a 32-char lowercase hex string + '\0' into out. */
void md5_hex(const void *data, size_t len, char out[33]);
int  md5_file_hex(const char *path, char out[33]); /* returns 0 on success, -1 on error */

#endif
