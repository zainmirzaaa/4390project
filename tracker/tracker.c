/*
 * tracker.c - CS 4390 P2P file sharing project: multithreaded tracker server
 *
 * The tracker keeps one "<filename>.track" file per shared file in its shared
 * directory (torrents/ by default) and answers four commands from peers:
 *
 *   REQ LIST                                                -> list of tracker files
 *   GET <filename>.track                                    -> contents of one tracker file
 *   createtracker <file> <size> <desc> <md5> <ip> <port>    -> create a tracker file
 *   updatetracker <file> <start> <end> <ip> <port>          -> add/refresh a peer entry
 *
 * Every accepted connection is handed to its own detached worker thread. The
 * worker reads exactly one request, sends the reply, closes the socket and exits.
 * A single mutex serializes access to the tracker files so two threads never
 * read/write the same file at the same time.
 *
 * Configuration is read from "sconfig" (or the path given as argv[1]):
 *   line 1: port the tracker listens on
 *   line 2: shared directory for tracker files (e.g. torrents)
 *   line 3 (optional): seconds without an update before a peer is considered dead (default 900)
 *
 * Usage: ./tracker [config_file]
 */

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "md5.h"

#define DEFAULT_PORT      3490
#define DEFAULT_DIR       "torrents"
#define DEFAULT_TIMEOUT   900          /* 15 minutes, matches the peer's default update interval */
#define MAX_REQUEST       4096         /* longest request line we accept */
#define MAX_TOKENS        64
#define MAX_NAME          256
#define MAX_TRACKER_FILE  (1024 * 1024) /* refuse to load tracker files bigger than 1 MB */
#define RECV_TIMEOUT_SEC  10           /* drop clients that connect and never send anything */

/* ------------------------------------------------------------------------- */
/* Global configuration and locks                                            */
/* ------------------------------------------------------------------------- */

static int  g_port = DEFAULT_PORT;
static char g_dir[512] = DEFAULT_DIR;
static long g_peer_timeout = DEFAULT_TIMEOUT;

static pthread_mutex_t g_file_lock = PTHREAD_MUTEX_INITIALIZER; /* guards tracker files */
static pthread_mutex_t g_log_lock  = PTHREAD_MUTEX_INITIALIZER; /* keeps log lines from mixing */

/* Info handed to each worker thread */
typedef struct {
    int  fd;
    char ip[INET_ADDRSTRLEN];
} client_t;

/* Parsed header of a tracker file (used by LIST and updatetracker) */
typedef struct {
    char name[MAX_NAME];
    long long size;
    char md5[33];
} tracker_info_t;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

/* Print one timestamped event line to the screen. */
static void log_event(const char *fmt, ...)
{
    char ts[16];
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    strftime(ts, sizeof(ts), "%H:%M:%S", &tm_now);

    pthread_mutex_lock(&g_log_lock);
    printf("[%s] ", ts);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    pthread_mutex_unlock(&g_log_lock);
}

/* Remove leading and trailing whitespace in place. Returns s. */
static char *trim(char *s)
{
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);

    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    return s;
}

/* Strip the optional "<" ... ">" wrapper the spec puts around messages. */
static void strip_brackets(char *s)
{
    trim(s);
    size_t len = strlen(s);
    if (len > 0 && s[0] == '<') {
        memmove(s, s + 1, len);
        len--;
    }
    if (len > 0 && s[len - 1] == '>') s[--len] = '\0';
    trim(s);
}

/* Send the whole buffer, retrying on short writes. Returns 0 or -1. */
static int send_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, buf, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* printf-style send. Returns 0 or -1. */
static int send_fmt(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = sizeof(buf) - 1;
    return send_all(fd, buf, (size_t)n);
}

/*
 * Read one request from the socket. A request ends at the first '\n'.
 * Because TCP is a byte stream, one recv() might return only part of the line,
 * so we keep reading until we see the newline. To also support clients that
 * forget the '\n', we stop if the client pauses for 500 ms after sending data,
 * or if it closes its side of the connection.
 * Returns the number of bytes read (0 = nothing received) or -1 on error.
 */
static int read_request(int fd, char *buf, size_t size)
{
    size_t used = 0;
    struct timeval tv = { RECV_TIMEOUT_SEC, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    while (used < size - 1) {
        ssize_t n = recv(fd, buf + used, size - 1 - used, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if ((errno == EAGAIN || errno == EWOULDBLOCK) && used > 0) break; /* pause after data */
            return -1;
        }
        if (n == 0) break; /* client closed its side */
        used += (size_t)n;
        buf[used] = '\0';
        if (memchr(buf, '\n', used)) break;

        /* got data but no newline yet: wait a short time for the rest */
        struct timeval short_tv = { 0, 500000 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &short_tv, sizeof(short_tv));
    }
    buf[used] = '\0';

    char *nl = strchr(buf, '\n'); /* only the first line is the request */
    if (nl) *nl = '\0';
    return (int)used;
}

/* Split s on whitespace into tokens (modifies s). Returns the token count. */
static int tokenize(char *s, char *tokens[], int max)
{
    int count = 0;
    char *save = NULL;
    for (char *tok = strtok_r(s, " \t\r\n", &save); tok && count < max;
         tok = strtok_r(NULL, " \t\r\n", &save)) {
        tokens[count++] = tok;
    }
    return count;
}

/* Non-negative integer check, e.g. file sizes and byte offsets. */
static int parse_ll(const char *s, long long *out)
{
    if (!s || !*s) return -1;
    for (const char *p = s; *p; p++)
        if (!isdigit((unsigned char)*p)) return -1;
    errno = 0;
    long long v = strtoll(s, NULL, 10);
    if (errno == ERANGE) return -1;
    *out = v;
    return 0;
}

static int valid_port(const char *s)
{
    long long p;
    return parse_ll(s, &p) == 0 && p >= 1 && p <= 65535;
}

static int valid_ip(const char *s)
{
    struct in_addr addr;
    return inet_pton(AF_INET, s, &addr) == 1;
}

static int valid_md5(const char *s)
{
    if (strlen(s) != 32) return 0;
    for (const char *p = s; *p; p++)
        if (!isxdigit((unsigned char)*p)) return 0;
    return 1;
}

/*
 * File names come straight from the network, so reject anything that could
 * escape the shared directory (like "../../etc/passwd") or break the format.
 */
static int valid_filename(const char *s)
{
    size_t len = strlen(s);
    if (len == 0 || len >= MAX_NAME - 7) return 0; /* leave room for ".track" */
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return 0;
    for (const char *p = s; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':' || iscntrl((unsigned char)*p)) return 0;
    }
    return 1;
}

static int ends_with(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lx = strlen(suffix);
    return ls >= lx && strcmp(s + ls - lx, suffix) == 0;
}

/* Build "<dir>/<name>.track". Accepts names with or without ".track". */
static void tracker_path(const char *name, char *out, size_t size)
{
    if (ends_with(name, ".track"))
        snprintf(out, size, "%s/%s", g_dir, name);
    else
        snprintf(out, size, "%s/%s.track", g_dir, name);
}

/* Read a whole file into a malloc'd buffer. Caller frees. Returns NULL on error. */
static char *read_whole_file(const char *path, size_t *len_out)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;

    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || st.st_size > MAX_TRACKER_FILE) {
        fclose(fp);
        return NULL;
    }

    char *buf = malloc((size_t)st.st_size + 1);
    if (!buf) { fclose(fp); return NULL; }

    size_t n = fread(buf, 1, (size_t)st.st_size, fp);
    if (ferror(fp)) { free(buf); fclose(fp); return NULL; }
    fclose(fp);

    buf[n] = '\0';
    if (len_out) *len_out = n;
    return buf;
}

/* Is this line part of the header/comments rather than a peer entry? */
static int is_header_line(const char *line)
{
    return line[0] == '\0' || line[0] == '#' ||
           strncasecmp(line, "Filename:", 9) == 0 ||
           strncasecmp(line, "Filesize:", 9) == 0 ||
           strncasecmp(line, "Description:", 12) == 0 ||
           strncasecmp(line, "MD5:", 4) == 0;
}

/* Pull Filename / Filesize / MD5 out of tracker file text. Returns 0 if all found. */
static int parse_tracker_header(const char *text, tracker_info_t *info)
{
    int have_name = 0, have_size = 0, have_md5 = 0;
    char *copy = strdup(text);
    if (!copy) return -1;

    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        trim(line);
        if (strncasecmp(line, "Filename:", 9) == 0) {
            char *v = trim(line + 9);
            snprintf(info->name, sizeof(info->name), "%s", v);
            have_name = 1;
        } else if (strncasecmp(line, "Filesize:", 9) == 0) {
            have_size = (parse_ll(trim(line + 9), &info->size) == 0);
        } else if (strncasecmp(line, "MD5:", 4) == 0) {
            char *v = trim(line + 4);
            snprintf(info->md5, sizeof(info->md5), "%s", v);
            have_md5 = 1;
        }
    }
    free(copy);
    return (have_name && have_size && have_md5) ? 0 : -1;
}

/* Growable string buffer for building new tracker file contents. */
typedef struct {
    char *data;
    size_t len, cap;
} strbuf_t;

static int sb_append(strbuf_t *sb, const char *fmt, ...)
{
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        size_t room = sb->cap - sb->len;
        int n = vsnprintf(sb->data ? sb->data + sb->len : NULL, sb->data ? room : 0, fmt, ap);
        va_end(ap);
        if (n < 0) return -1;
        if (sb->data && (size_t)n < room) {
            sb->len += (size_t)n;
            return 0;
        }
        size_t new_cap = sb->cap ? sb->cap * 2 : 1024;
        while (new_cap < sb->len + (size_t)n + 1) new_cap *= 2;
        char *p = realloc(sb->data, new_cap);
        if (!p) return -1;
        sb->data = p;
        sb->cap = new_cap;
    }
}

/* Write data to path safely: write a temp file, then rename over the original. */
static int write_file_atomic(const char *path, const char *data, size_t len)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -1;
    if (fwrite(data, 1, len, fp) != len || fclose(fp) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Command handlers                                                          */
/* ------------------------------------------------------------------------- */

static int compare_info(const void *a, const void *b)
{
    return strcmp(((const tracker_info_t *)a)->name, ((const tracker_info_t *)b)->name);
}

/*
 * REQ LIST
 * Reply:  <REP LIST X>\n  <1 name size md5>\n ...  <REP LIST END>\n
 */
static void handle_list(const client_t *c)
{
    tracker_info_t *list = NULL;
    int count = 0, cap = 0;

    pthread_mutex_lock(&g_file_lock);
    DIR *dir = opendir(g_dir);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (!ends_with(ent->d_name, ".track") || strlen(ent->d_name) <= 6) continue;

            char path[1024];
            snprintf(path, sizeof(path), "%s/%s", g_dir, ent->d_name);
            char *text = read_whole_file(path, NULL);
            if (!text) continue;

            tracker_info_t info;
            if (parse_tracker_header(text, &info) == 0) {
                if (count == cap) {
                    int new_cap = cap ? cap * 2 : 16;
                    tracker_info_t *p = realloc(list, (size_t)new_cap * sizeof(*p));
                    if (!p) { free(text); break; }
                    list = p;
                    cap = new_cap;
                }
                list[count++] = info;
            } else {
                log_event("WARNING: skipping malformed tracker file %s", ent->d_name);
            }
            free(text);
        }
        closedir(dir);
    } else {
        log_event("ERROR: cannot open shared directory '%s': %s", g_dir, strerror(errno));
    }
    pthread_mutex_unlock(&g_file_lock);

    qsort(list, (size_t)count, sizeof(*list), compare_info); /* stable, readable order */

    int ok = send_fmt(c->fd, "<REP LIST %d>\n", count) == 0;
    for (int i = 0; ok && i < count; i++)
        ok = send_fmt(c->fd, "<%d %s %lld %s>\n", i + 1, list[i].name, list[i].size, list[i].md5) == 0;
    if (ok) ok = send_fmt(c->fd, "<REP LIST END>\n") == 0;

    free(list);
    log_event("%s: REQ LIST -> sent %d tracker file(s)%s", c->ip, count, ok ? "" : " (send failed)");
}

/*
 * GET <filename>.track
 * Reply:  <REP GET BEGIN>\n <tracker file content> <REP GET END md5>\n
 * The md5 is computed over the exact tracker file bytes that were sent, so
 * the peer can verify it received the file intact.
 * If the file does not exist we reply <GET invalid>\n (spec leaves this open).
 */
static void handle_get(const client_t *c, char *tokens[], int ntok)
{
    if (ntok != 2 || !valid_filename(tokens[1])) {
        send_fmt(c->fd, "<GET invalid>\n");
        log_event("%s: GET -> invalid request", c->ip);
        return;
    }

    char path[1024];
    tracker_path(tokens[1], path, sizeof(path));

    pthread_mutex_lock(&g_file_lock);
    size_t len = 0;
    char *text = read_whole_file(path, &len);
    pthread_mutex_unlock(&g_file_lock);

    if (!text) {
        send_fmt(c->fd, "<GET invalid>\n");
        log_event("%s: GET %s -> no such tracker file", c->ip, tokens[1]);
        return;
    }

    char md5[33];
    md5_hex(text, len, md5);

    int ok = send_fmt(c->fd, "<REP GET BEGIN>\n") == 0 &&
             send_all(c->fd, text, len) == 0 &&
             (len == 0 || text[len - 1] == '\n' || send_all(c->fd, "\n", 1) == 0) &&
             send_fmt(c->fd, "<REP GET END %s>\n", md5) == 0;
    free(text);

    log_event("%s: GET %s -> %s", c->ip, tokens[1], ok ? "sent" : "send failed");
}

/*
 * createtracker <filename> <filesize> <description> <md5> <ip> <port>
 * Reply: <createtracker succ|fail|ferr>\n
 *
 * Description is optional. If a user types a description with spaces during
 * manual testing, the extra words are joined with '_' so the format still holds.
 */
static void handle_createtracker(const client_t *c, char *tokens[], int ntok)
{
    if (ntok < 6) {
        send_fmt(c->fd, "<createtracker fail>\n");
        log_event("%s: createtracker -> fail (expected: filename filesize description md5 ip port)", c->ip);
        return;
    }

    const char *fname = tokens[1];
    const char *size_s = tokens[2];
    const char *md5 = tokens[ntok - 3];
    const char *ip = tokens[ntok - 2];
    const char *port = tokens[ntok - 1];

    char desc[1024] = "";
    for (int i = 3; i < ntok - 3; i++) {
        if (desc[0]) strncat(desc, "_", sizeof(desc) - strlen(desc) - 1);
        strncat(desc, tokens[i], sizeof(desc) - strlen(desc) - 1);
    }

    long long size;
    if (!valid_filename(fname) || parse_ll(size_s, &size) != 0 || !valid_md5(md5) ||
        !valid_ip(ip) || !valid_port(port)) {
        send_fmt(c->fd, "<createtracker fail>\n");
        log_event("%s: createtracker %s -> fail (bad arguments)", c->ip, fname);
        return;
    }

    char path[1024];
    tracker_path(fname, path, sizeof(path));

    strbuf_t sb = {0};
    int built = sb_append(&sb, "Filename: %s\n", fname) == 0 &&
                sb_append(&sb, "Filesize: %lld\n", size) == 0 &&
                sb_append(&sb, "Description: %s\n", desc) == 0 &&
                sb_append(&sb, "MD5: %s\n", md5) == 0 &&
                sb_append(&sb, "#list of peers follows next\n") == 0 &&
                /* the creator is a seed, so it has the whole file: bytes 0..filesize */
                sb_append(&sb, "%s:%s:0:%lld:%ld\n", ip, port, size, (long)time(NULL)) == 0;
    if (!built) {
        free(sb.data);
        send_fmt(c->fd, "<createtracker fail>\n");
        log_event("%s: createtracker %s -> fail (out of memory)", c->ip, fname);
        return;
    }

    const char *result;
    pthread_mutex_lock(&g_file_lock);
    /* O_EXCL makes "check if exists" and "create" a single atomic step */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        result = (errno == EEXIST) ? "ferr" : "fail";
    } else {
        ssize_t w = write(fd, sb.data, sb.len);
        if (close(fd) != 0 || w != (ssize_t)sb.len) {
            unlink(path);
            result = "fail";
        } else {
            result = "succ";
        }
    }
    pthread_mutex_unlock(&g_file_lock);
    free(sb.data);

    send_fmt(c->fd, "<createtracker %s>\n", result);
    log_event("%s: createtracker %s %lld %s %s %s:%s -> %s",
              c->ip, fname, size, desc[0] ? desc : "(no description)", md5, ip, port, result);
}

/*
 * updatetracker <filename> <start_byte> <end_byte> <ip> <port>
 * Reply: <updatetracker filename ferr|succ|fail>\n
 *
 * Adds the peer if it is new, refreshes its byte range and timestamp if it is
 * already listed, and removes any peer whose last update is older than the
 * configured timeout (a "dead" peer).
 */
static void handle_updatetracker(const client_t *c, char *tokens[], int ntok)
{
    const char *fname = ntok >= 2 ? tokens[1] : "";

    long long start, end;
    if (ntok != 6 || !valid_filename(fname) || parse_ll(tokens[2], &start) != 0 ||
        parse_ll(tokens[3], &end) != 0 || start > end ||
        !valid_ip(tokens[4]) || !valid_port(tokens[5])) {
        send_fmt(c->fd, "<updatetracker %s fail>\n", valid_filename(fname) ? fname : "");
        log_event("%s: updatetracker %s -> fail (bad arguments)", c->ip, fname);
        return;
    }
    const char *ip = tokens[4];
    long port = strtol(tokens[5], NULL, 10);

    char path[1024];
    tracker_path(fname, path, sizeof(path));

    const char *result = "fail";
    int removed = 0, added = 0;
    long now = (long)time(NULL);

    pthread_mutex_lock(&g_file_lock);

    size_t len = 0;
    char *text = read_whole_file(path, &len);
    if (!text) {
        result = (errno == ENOENT || access(path, F_OK) != 0) ? "ferr" : "fail";
        pthread_mutex_unlock(&g_file_lock);
        send_fmt(c->fd, "<updatetracker %s %s>\n", fname, result);
        log_event("%s: updatetracker %s -> %s", c->ip, fname, result);
        return;
    }

    tracker_info_t info = {0};
    if (parse_tracker_header(text, &info) != 0 || end > info.size) {
        free(text);
        pthread_mutex_unlock(&g_file_lock);
        send_fmt(c->fd, "<updatetracker %s fail>\n", fname);
        log_event("%s: updatetracker %s -> fail (%s)", c->ip, fname,
                  end > info.size ? "byte range past end of file" : "corrupt tracker file");
        return;
    }

    strbuf_t sb = {0};
    int found = 0, ok = 1;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line && ok; line = strtok_r(NULL, "\n", &save)) {
        trim(line);
        if (is_header_line(line)) {
            ok = sb_append(&sb, "%s\n", line) == 0;
            continue;
        }

        /* peer line: ip:port:start:end:timestamp */
        char p_ip[64];
        long p_port;
        long long p_start, p_end;
        long p_ts;
        if (sscanf(line, "%63[^:]:%ld:%lld:%lld:%ld", p_ip, &p_port, &p_start, &p_end, &p_ts) != 5) {
            ok = sb_append(&sb, "%s\n", line) == 0; /* keep unknown lines untouched */
            continue;
        }

        if (strcmp(p_ip, ip) == 0 && p_port == port) {
            /* existing peer: refresh its range and timestamp */
            ok = sb_append(&sb, "%s:%ld:%lld:%lld:%ld\n", ip, port, start, end, now) == 0;
            found = 1;
        } else if (now - p_ts > g_peer_timeout) {
            /* dead peer: hasn't updated within the timeout, drop it */
            removed++;
            log_event("Removed dead peer %s:%ld from %s (last update %lds ago)",
                      p_ip, p_port, fname, now - p_ts);
        } else {
            ok = sb_append(&sb, "%s:%ld:%lld:%lld:%ld\n", p_ip, p_port, p_start, p_end, p_ts) == 0;
        }
    }
    if (ok && !found) {
        ok = sb_append(&sb, "%s:%ld:%lld:%lld:%ld\n", ip, port, start, end, now) == 0;
        added = 1;
    }
    free(text);

    if (ok && write_file_atomic(path, sb.data, sb.len) == 0) result = "succ";
    pthread_mutex_unlock(&g_file_lock);
    free(sb.data);

    send_fmt(c->fd, "<updatetracker %s %s>\n", fname, result);
    log_event("%s: updatetracker %s %lld-%lld %s:%ld -> %s (%s peer%s)", c->ip, fname, start, end,
              ip, port, result, added ? "new" : "existing",
              removed ? ", removed dead peers" : "");
}

/* ------------------------------------------------------------------------- */
/* Worker thread and server setup                                            */
/* ------------------------------------------------------------------------- */

/* Each connection gets one of these threads: read one request, reply, close. */
static void *peer_handler(void *arg)
{
    client_t *c = (client_t *)arg;
    char request[MAX_REQUEST];

    int n = read_request(c->fd, request, sizeof(request));
    if (n <= 0) {
        if (n < 0) log_event("%s: connection error or timeout before request", c->ip);
        close(c->fd);
        free(c);
        return NULL;
    }

    strip_brackets(request);

    char *tokens[MAX_TOKENS];
    int ntok = tokenize(request, tokens, MAX_TOKENS);

    if (ntok == 0) {
        /* empty line: nothing to do */
    } else if (strcasecmp(tokens[0], "REQ") == 0 && ntok == 2 && strcasecmp(tokens[1], "LIST") == 0) {
        handle_list(c);
    } else if (strcasecmp(tokens[0], "LIST") == 0 && ntok == 1) {
        handle_list(c); /* accept bare "LIST" too, for manual testing */
    } else if (strcasecmp(tokens[0], "GET") == 0) {
        handle_get(c, tokens, ntok);
    } else if (strcasecmp(tokens[0], "createtracker") == 0) {
        handle_createtracker(c, tokens, ntok);
    } else if (strcasecmp(tokens[0], "updatetracker") == 0) {
        handle_updatetracker(c, tokens, ntok);
    } else {
        send_fmt(c->fd, "<ERROR unknown command>\n");
        log_event("%s: unknown command '%s'", c->ip, tokens[0]);
    }

    close(c->fd); /* spec: close as soon as the reply is sent */
    free(c);
    return NULL;
}

/* Read sconfig. Missing file or lines fall back to defaults. */
static void load_config(const char *path)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        log_event("Config '%s' not found, using defaults (port %d, dir %s)", path, g_port, g_dir);
        return;
    }

    char line[512];
    int lineno = 0;
    while (fgets(line, sizeof(line), fp)) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#') continue; /* allow blank lines and comments */
        lineno++;
        if (lineno == 1) {
            long long p;
            if (parse_ll(line, &p) == 0 && p >= 1 && p <= 65535) g_port = (int)p;
            else log_event("Bad port '%s' in config, using %d", line, g_port);
        } else if (lineno == 2) {
            snprintf(g_dir, sizeof(g_dir), "%s", line);
        } else if (lineno == 3) {
            long long t;
            if (parse_ll(line, &t) == 0 && t > 0) g_peer_timeout = (long)t;
            else log_event("Bad peer timeout '%s' in config, using %ld", line, g_peer_timeout);
        }
    }
    fclose(fp);
}

int main(int argc, char *argv[])
{
    const char *config_path = argc > 1 ? argv[1] : "sconfig";

    signal(SIGPIPE, SIG_IGN); /* a peer hanging up mid-reply must not kill the server */
    load_config(config_path);

    /* make sure the shared directory exists */
    if (mkdir(g_dir, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "Cannot create shared directory '%s': %s\n", g_dir, strerror(errno));
        return 1;
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }

    /* lets us restart the tracker right away without "Address already in use" */
    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY); /* listen on every interface */

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "bind failed on port %d: %s\n", g_port, strerror(errno));
        close(listen_fd);
        return 1;
    }
    if (listen(listen_fd, 64) < 0) {
        perror("listen");
        close(listen_fd);
        return 1;
    }

    log_event("Tracker server listening on port %d (shared dir: %s, peer timeout: %lds)",
              g_port, g_dir, g_peer_timeout);

    for (;;) {
        struct sockaddr_in peer_addr;
        socklen_t peer_len = sizeof(peer_addr);
        int fd = accept(listen_fd, (struct sockaddr *)&peer_addr, &peer_len);
        if (fd < 0) {
            if (errno != EINTR) log_event("accept failed: %s", strerror(errno));
            continue; /* one failed accept should not stop the server */
        }

        client_t *c = malloc(sizeof(*c));
        if (!c) {
            log_event("Out of memory, dropping connection");
            close(fd);
            continue;
        }
        c->fd = fd;
        inet_ntop(AF_INET, &peer_addr.sin_addr, c->ip, sizeof(c->ip));

        /* hand the connection to a new worker thread right away */
        pthread_t tid;
        if (pthread_create(&tid, NULL, peer_handler, c) != 0) {
            log_event("Cannot create worker thread for %s", c->ip);
            close(fd);
            free(c);
            continue;
        }
        pthread_detach(tid); /* thread cleans itself up when done */
    }

    close(listen_fd);
    return 0;
}
