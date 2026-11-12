/* p2p_util.h - small socket/string helpers shared by the peer transfer module */
#ifndef P2P_UTIL_H
#define P2P_UTIL_H
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>

/* Send exactly len bytes (send() may send less). 0 = ok, -1 = error */
static inline int send_all(int fd, const void *buf, size_t len) {
    const char *p = buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        p += n; len -= (size_t)n;
    }
    return 0;
}

/* Receive exactly len bytes. 0 = ok, -1 = error or connection closed early */
static inline int recv_all(int fd, void *buf, size_t len) {
    char *p = buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1;
        p += n; len -= (size_t)n;
    }
    return 0;
}

/* Read one '\n'-terminated line (newline/CR removed). Returns length, -1 on error/EOF */
static inline int read_line(int fd, char *buf, size_t max) {
    size_t i = 0; char c;
    while (i < max - 1) {
        ssize_t n = recv(fd, &c, 1, 0);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) { if (i == 0) return -1; break; }
        if (c == '\n') break;
        if (c != '\r') buf[i++] = c;
    }
    buf[i] = '\0';
    return (int)i;
}

/* Turn "<GET movie.track >" or "GET movie.track" into "GET movie.track" (in place) */
static inline void strip_brackets(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == ' ' || s[n-1] == '>' || s[n-1] == '\t')) s[--n] = '\0';
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '<') p++;
    memmove(s, p, strlen(p) + 1);
}

/* File names coming off the network must not escape the shared directory */
static inline int safe_name(const char *s) {
    if (!s || !*s || strlen(s) > 200) return 0;
    if (strchr(s, '/') || strchr(s, '\\') || strstr(s, "..")) return 0;
    return 1;
}
#endif
