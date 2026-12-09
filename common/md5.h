#ifndef MD5_H
#define MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[4];
    uint64_t total_len;
    uint8_t  buf[64];
    size_t   buf_len;
} md5_ctx;

void md5_init(md5_ctx *ctx);
void md5_update(md5_ctx *ctx, const void *data, size_t len);
void md5_final(md5_ctx *ctx, uint8_t digest[16]);

void md5_hex(const void *data, size_t len, char out[33]);
int  md5_file_hex(const char *path, char out[33]);

#endif
