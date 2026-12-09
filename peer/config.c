#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "config.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

struct Config cfg;

static void clean_line(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) {
        p++;
    }
    if (p != s) {
        memmove(s, p, strlen(p) + 1);
    }

    if (s[0] == '#') {
        s[0] = '\0';
        return;
    }

    for (char *q = s; *q; q++) {
        if (*q == '#' && q > s && isspace((unsigned char)q[-1])) {
            *q = '\0';
            break;
        }
    }

    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
}

static int parse_int_strict(const char *s, int *out) {
    if (!s || !*s) {
        return -1;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return -1;
    }
    if (v < INT_MIN || v > INT_MAX) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

static int next_config_line(FILE *f, char *buf, size_t size) {
    while (fgets(buf, (int)size, f)) {
        if (strchr(buf, '\n') == NULL && !feof(f)) {
            int ch;
            while ((ch = fgetc(f)) != '\n' && ch != EOF) {
            }
        }
        clean_line(buf);
        if (buf[0] != '\0') {
            return 1;
        }
    }
    return 0;
}

static int parse_client_config(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "Failed to open client config '%s': %s\n", path, strerror(errno));
        return -1;
    }

    char line[1024];
    int lineno = 0;
    while (next_config_line(f, line, sizeof(line))) {
        lineno++;
        if (lineno == 1) {
            int port = 0;
            if (parse_int_strict(line, &port) != 0 || port < 1 || port > 65535) {
                fprintf(stderr, "Invalid tracker port '%s' in %s\n", line, path);
                fclose(f);
                return -1;
            }
            cfg.tracker_port = port;
        } else if (lineno == 2) {
            if (strlen(line) >= sizeof(cfg.tracker_ip)) {
                fprintf(stderr, "Tracker IP too long in %s\n", path);
                fclose(f);
                return -1;
            }
            snprintf(cfg.tracker_ip, sizeof(cfg.tracker_ip), "%s", line);
        } else if (lineno == 3) {
            int interval = 0;
            if (parse_int_strict(line, &interval) == 0 && interval > 0) {
                cfg.update_interval = interval;
            } else {
                fprintf(stderr, "Invalid update interval '%s' in %s, using default %d\n",
                        line, path, DEFAULT_UPDATE_INTERVAL);
            }
        }
    }
    fclose(f);

    if (lineno < 2 || cfg.tracker_port <= 0 || cfg.tracker_ip[0] == '\0') {
        fprintf(stderr, "Incomplete client config '%s' (expected tracker port and IP)\n", path);
        return -1;
    }
    return 0;
}

static int parse_server_config(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "Failed to open server config '%s': %s\n", path, strerror(errno));
        return -1;
    }

    char line[1024];
    int lineno = 0;
    while (next_config_line(f, line, sizeof(line))) {
        lineno++;
        if (lineno == 1) {
            int port = 0;
            if (parse_int_strict(line, &port) != 0 || port < 1 || port > 65535) {
                fprintf(stderr, "Invalid listen port '%s' in %s\n", line, path);
                fclose(f);
                return -1;
            }
            cfg.listen_port = port;
        } else if (lineno == 2) {
            if (strlen(line) >= sizeof(cfg.shared_dir)) {
                fprintf(stderr, "Shared directory path too long in %s\n", path);
                fclose(f);
                return -1;
            }
            snprintf(cfg.shared_dir, sizeof(cfg.shared_dir), "%s", line);
        }
    }
    fclose(f);

    if (lineno < 2 || cfg.listen_port <= 0 || cfg.shared_dir[0] == '\0') {
        fprintf(stderr, "Incomplete server config '%s' (expected listen port and shared dir)\n", path);
        return -1;
    }
    return 0;
}

void detect_local_ip(const char *tracker_ip, int tracker_port, char *out_ip, size_t size) {
    if (!out_ip || size == 0) {
        return;
    }
    snprintf(out_ip, size, "%s", "127.0.0.1");

    if (!tracker_ip || !*tracker_ip || tracker_port <= 0 || tracker_port > 65535) {
        return;
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)tracker_port);

    if (inet_pton(AF_INET, tracker_ip, &dst.sin_addr) != 1) {
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;

        struct addrinfo *res = NULL;
        if (getaddrinfo(tracker_ip, NULL, &hints, &res) != 0 || !res) {
            return;
        }
        if (res->ai_family == AF_INET && res->ai_addrlen == sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *in = (const struct sockaddr_in *)res->ai_addr;
            dst.sin_addr = in->sin_addr;
        } else {
            freeaddrinfo(res);
            return;
        }
        freeaddrinfo(res);
    }

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        return;
    }

    if (connect(sock, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in local;
        socklen_t len = sizeof(local);
        memset(&local, 0, sizeof(local));
        if (getsockname(sock, (struct sockaddr *)&local, &len) == 0 &&
            local.sin_family == AF_INET &&
            local.sin_addr.s_addr != htonl(INADDR_ANY)) {
            char ip_buf[INET_ADDRSTRLEN];
            if (inet_ntop(AF_INET, &local.sin_addr, ip_buf, sizeof(ip_buf)) != NULL) {
                snprintf(out_ip, size, "%s", ip_buf);
            }
        }
    }

    close(sock);
}

int load_config(const char *client_cfg, const char *server_cfg) {
    const char *cpath = (client_cfg && *client_cfg) ? client_cfg : DEFAULT_CLIENT_CFG;
    const char *spath = (server_cfg && *server_cfg) ? server_cfg : DEFAULT_SERVER_CFG;

    memset(&cfg, 0, sizeof(cfg));
    cfg.update_interval = DEFAULT_UPDATE_INTERVAL;
    snprintf(cfg.my_ip, sizeof(cfg.my_ip), "%s", "127.0.0.1");

    if (parse_client_config(cpath) != 0) {
        return -1;
    }
    if (parse_server_config(spath) != 0) {
        return -1;
    }

    detect_local_ip(cfg.tracker_ip, cfg.tracker_port, cfg.my_ip, sizeof(cfg.my_ip));
    return 0;
}
