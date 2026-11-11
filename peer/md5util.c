#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <openssl/md5.h>
#include "md5util.h"

int md5_buf(const unsigned char *data, size_t len, char *out_hex) {
    unsigned char hash[MD5_DIGEST_LENGTH];
    MD5(data, len, hash);
    
    for(int i = 0; i < MD5_DIGEST_LENGTH; i++) {
        sprintf(out_hex + (i * 2), "%02x", hash[i]);
    }
    out_hex[32] = '\0';
    return 0;
}

int md5_file(const char *path, char *out_hex, long long *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    MD5_CTX md5_ctx;
    MD5_Init(&md5_ctx);
    
    unsigned char buf[4096];
    size_t bytes;
    long long total_size = 0;

    while ((bytes = fread(buf, 1, sizeof(buf), f)) != 0) {
        MD5_Update(&md5_ctx, buf, bytes);
        total_size += bytes;
    }

    if (ferror(f)) {
        fclose(f);
        return -1;
    }

    unsigned char hash[MD5_DIGEST_LENGTH];
    MD5_Final(hash, &md5_ctx);
    fclose(f);

    for(int i = 0; i < MD5_DIGEST_LENGTH; i++) {
        sprintf(out_hex + (i * 2), "%02x", hash[i]);
    }
    out_hex[32] = '\0';
    
    if (out_size) *out_size = total_size;
    return 0;
}
