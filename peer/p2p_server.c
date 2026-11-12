/* p2p_server.c - serves file chunks to other peers (the "server thread" of a peer) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "p2p_util.h"
#include "p2p.h"

static char my_id[64] = "peer";
static char share_dir[256] = "shared";
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

void p2p_set_id(const char *id) { snprintf(my_id, sizeof my_id, "%.60s", id); }

void p2p_log(const char *fmt, ...) {
    char buf[1024]; va_list ap;
    int n = snprintf(buf, sizeof buf, "[%s] ", my_id);
    va_start(ap, fmt); vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap); va_end(ap);
    pthread_mutex_lock(&log_lock);
    printf("%s\n", buf); fflush(stdout);
    pthread_mutex_unlock(&log_lock);
}

typedef struct { int fd; char ip[INET_ADDRSTRLEN]; } conn_t;

/* One thread per connected peer. A peer may send many GET requests on one connection. */
static void *serve_connection(void *arg) {
    conn_t *c = arg;
    char line[512], last[256] = "";
    long total = 0;
    p2p_log("peer %s connected", c->ip);

    while (read_line(c->fd, line, sizeof line) >= 0) {
        strip_brackets(line);
        char name[256]; long start, len;

        /* malformed request, or chunk larger than 1024 bytes -> <GET invalid> */
        if (strncasecmp(line, "GET ", 4) != 0 ||
            sscanf(line + 4, "%255s %ld %ld", name, &start, &len) != 3 ||
            len <= 0 || len > CHUNK_SIZE || start < 0) {
            p2p_log("rejected bad request from %s: %s", c->ip, line);
            send_all(c->fd, "<GET invalid>\n", 14);
            continue;
        }

        char path[512], hdr[64], data[CHUNK_SIZE];
        snprintf(path, sizeof path, "%s/%s", share_dir, name);
        int fd = safe_name(name) ? open(path, O_RDONLY) : -1;
        ssize_t n = fd >= 0 ? pread(fd, data, (size_t)len, start) : -1;
        if (fd >= 0) close(fd);

        if (n <= 0) { send_all(c->fd, "<GET ferr>\n", 11); continue; }

        snprintf(hdr, sizeof hdr, "<GET succ %zd>\n", n);
        if (send_all(c->fd, hdr, strlen(hdr)) < 0 || send_all(c->fd, data, (size_t)n) < 0) break;
        total += n;
        snprintf(last, sizeof last, "%s", name);
    }
    if (total) p2p_log("file %s: sent %ld bytes to %s", last, total, c->ip);
    close(c->fd);
    free(c);
    return NULL;
}

static void *accept_loop(void *arg) {
    int s = (int)(long)arg;
    for (;;) {
        struct sockaddr_in cli; socklen_t cl = sizeof cli;
        int fd = accept(s, (struct sockaddr *)&cli, &cl);
        if (fd < 0) continue;
        conn_t *c = malloc(sizeof *c);
        if (!c) { close(fd); continue; }
        c->fd = fd;
        inet_ntop(AF_INET, &cli.sin_addr, c->ip, sizeof c->ip);
        pthread_t th;
        if (pthread_create(&th, NULL, serve_connection, c) != 0) { close(fd); free(c); continue; }
        pthread_detach(th);
    }
    return NULL;
}

int p2p_start_server(int port, const char *shared_dir) {
    snprintf(share_dir, sizeof share_dir, "%s", shared_dir);
    int s = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    if (s < 0) return -1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 10) < 0) { close(s); return -1; }
    pthread_t th;
    if (pthread_create(&th, NULL, accept_loop, (void *)(long)s) != 0) { close(s); return -1; }
    pthread_detach(th);
    p2p_log("sharing '%s' on port %d", shared_dir, port);
    return 0;
}
