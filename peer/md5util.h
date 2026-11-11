#ifndef MD5UTIL_H
#define MD5UTIL_H
#include <stddef.h>

int md5_buf(const unsigned char *data, size_t len, char *out_hex);
int md5_file(const char *path, char *out_hex, long long *out_size);

#endif
