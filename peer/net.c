#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "net.h"

#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

static char g_tracker_ip[64] = "";
static int g_tracker_port = 0;
static char g_shared_dir[256] = "shared";

void net_init(const char *tracker_ip, int tracker_port, const char *shared_dir) {
    if (tracker_ip) {
        snprintf(g_tracker_ip, sizeof(g_tracker_ip), "%s", tracker_ip);
    } else {
        g_tracker_ip[0] = '\0';
    }
    g_tracker_port = tracker_port;

    if (shared_dir && *shared_dir) {
        snprintf(g_shared_dir, sizeof(g_shared_dir), "%s", shared_dir);
        size_t len = strlen(g_shared_dir);
        while (len > 1 && g_shared_dir[len - 1] == '/') {
            g_shared_dir[--len] = '\0';
        }
    } else {
        snprintf(g_shared_dir, sizeof(g_shared_dir), "%s", ".");
    }
}

static int send_all_bytes(int fd, const char *buf, size_t len) {
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, buf + sent, len - sent, flags);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

static int connect_tracker(void) {
    if (g_tracker_ip[0] == '\0' || g_tracker_port <= 0 || g_tracker_port > 65535) {
        fprintf(stderr, "Tracker address is not configured\n");
        return -1;
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", g_tracker_port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int rc = getaddrinfo(g_tracker_ip, port_str, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "Cannot resolve tracker %s:%s: %s\n",
                g_tracker_ip, port_str, gai_strerror(rc));
        return -1;
    }

    int fd = -1;
    int last_err = 0;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) {
            last_err = errno;
            continue;
        }

        struct timeval tv = {10, 0};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        if (connect(s, ai->ai_addr, ai->ai_addrlen) == 0) {
            fd = s;
            break;
        }
        last_err = errno;
        close(s);
    }
    freeaddrinfo(res);

    if (fd < 0) {
        fprintf(stderr, "Cannot connect to tracker %s:%d: %s\n",
                g_tracker_ip, g_tracker_port, strerror(last_err));
    }
    return fd;
}

int tracker_request(const char *msg, char **reply, size_t *n) {
    if (reply) *reply = NULL;
    if (n) *n = 0;
    if (!msg || !reply) return -1;

    int fd = connect_tracker();
    if (fd < 0) return -1;

    size_t mlen = strlen(msg);
    int need_nl = (mlen == 0 || msg[mlen - 1] != '\n');
    int send_ok = 0;
    if (need_nl) {
        char *out = malloc(mlen + 1);
        if (!out) {
            close(fd);
            return -1;
        }
        if (mlen > 0) memcpy(out, msg, mlen);
        out[mlen] = '\n';
        send_ok = (send_all_bytes(fd, out, mlen + 1) == 0);
        free(out);
    } else {
        send_ok = (send_all_bytes(fd, msg, mlen) == 0);
    }

    if (!send_ok) {
        fprintf(stderr, "Failed sending request to tracker: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    size_t cap = 4096;
    size_t used = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        return -1;
    }

    for (;;) {
        if (cap - used < 1024) {
            if (cap > (size_t)-1 / 2) {
                free(buf);
                close(fd);
                return -1;
            }
            size_t new_cap = cap * 2;
            char *tmp = realloc(buf, new_cap);
            if (!tmp) {
                free(buf);
                close(fd);
                return -1;
            }
            buf = tmp;
            cap = new_cap;
        }

        ssize_t r = recv(fd, buf + used, cap - 1 - used, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "Failed reading reply from tracker: %s\n", strerror(errno));
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        used += (size_t)r;
    }

    close(fd);
    buf[used] = '\0';
    *reply = buf;
    if (n) *n = used;
    return 0;
}

int shared_path(const char *name, char *path, size_t size) {
    if (!name || !*name || !path || size == 0) {
        return -1;
    }
    if (strcmp(name, ".") == 0 || strchr(name, '/') || strchr(name, '\\') || strstr(name, "..")) {
        return -1;
    }

    int written;
    if (strcmp(g_shared_dir, "/") == 0) {
        written = snprintf(path, size, "/%s", name);
    } else {
        written = snprintf(path, size, "%s/%s", g_shared_dir, name);
    }
    if (written < 0 || (size_t)written >= size) {
        return -1;
    }
    return 0;
}
