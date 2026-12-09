#include "md5util.h"

#if defined(__has_include)
#if __has_include("md5.h")
#include "md5.h"
#else
#include "../common/md5.h"
#endif
#else
#include "../common/md5.h"
#endif

#include <errno.h>
#include <sys/stat.h>

int md5_buf(const unsigned char *data, size_t len, char *out_hex) {
    if (!out_hex || (!data && len > 0)) {
        return -1;
    }
    md5_hex(data, len, out_hex);
    return 0;
}

int md5_file(const char *path, char *out_hex, long long *out_size) {
    if (!path || !out_hex) {
        return -1;
    }

    struct stat st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        return -1;
    }
    if (md5_file_hex(path, out_hex) != 0) {
        return -1;
    }
    if (out_size) {
        *out_size = (long long)st.st_size;
    }
    return 0;
}
