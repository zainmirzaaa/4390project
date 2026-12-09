#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "p2p_util.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_peer_id[64] = "peer";

void p2p_set_id(const char *id) {
    pthread_mutex_lock(&g_log_lock);
    if (id && *id) {
        snprintf(g_peer_id, sizeof(g_peer_id), "%s", id);
    } else {
        snprintf(g_peer_id, sizeof(g_peer_id), "%s", "peer");
    }
    pthread_mutex_unlock(&g_log_lock);
}

void p2p_log(const char *fmt, ...) {
    va_list ap;
    pthread_mutex_lock(&g_log_lock);
    printf("%s: ", g_peer_id);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    pthread_mutex_unlock(&g_log_lock);
}

int send_all(int fd, const void *buf, size_t len) {
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    const char *p = (const char *)buf;
    if (len > 0 && !p) {
        return -1;
    }
    while (len > 0) {
        ssize_t n = send(fd, p, len, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int recv_all(int fd, void *buf, size_t len) {
    char *p = (char *)buf;
    if (len > 0 && !p) {
        return -1;
    }
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int read_line(int fd, char *buf, size_t max) {
    if (!buf || max == 0) {
        return -1;
    }
    size_t i = 0;
    char c;
    while (i < max - 1) {
        ssize_t n = recv(fd, &c, 1, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            if (i == 0) return -1;
            break;
        }
        if (c == '\n') break;
        if (c != '\r') buf[i++] = c;
    }
    buf[i] = '\0';
    return (int)i;
}

void strip_brackets(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '>' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '<') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

int safe_name(const char *s) {
    if (!s || !*s || strlen(s) > 200) return 0;
    if (strcmp(s, ".") == 0) return 0;
    if (strchr(s, '/') || strchr(s, '\\') || strstr(s, "..")) return 0;
    return 1;
}
