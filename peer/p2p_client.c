#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "net.h"
#include "p2p_util.h"
#include "p2p.h"

typedef struct { char ip[64]; int port; long start, end, ts; } peer_t;
typedef struct { char name[256]; long size; peer_t peers[MAX_PEERS]; int npeers; } track_t;

static int parse_track(const char *path, track_t *t, const char *my_ip, int my_port) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    memset(t, 0, sizeof *t);
    char ln[512];
    while (fgets(ln, sizeof ln, f)) {
        if (ln[0] == '#') continue;
        if (!strncmp(ln, "Filename:", 9))      sscanf(ln + 9, "%255s", t->name);
        else if (!strncmp(ln, "Filesize:", 9)) t->size = atol(ln + 9);
        else if (ln[0] >= '0' && ln[0] <= '9' && t->npeers < MAX_PEERS) {
            peer_t p;
            if (sscanf(ln, "%63[^:]:%d:%ld:%ld:%ld", p.ip, &p.port, &p.start, &p.end, &p.ts) == 5 &&
                !(strcmp(p.ip, my_ip) == 0 && p.port == my_port))
                t->peers[t->npeers++] = p;
        }
    }
    fclose(f);
    return (t->name[0] && t->size >= 0) ? 0 : -1;
}

static int newest_first(const void *a, const void *b) {
    long x = ((const peer_t *)a)->ts, y = ((const peer_t *)b)->ts;
    return (y > x) - (y < x);
}

typedef struct {
    pthread_mutex_t lock;
    char *claimed, *done;
    int   nseg;
    const track_t *t;
    int   fd;
    const char *my_ip;
    int   my_port;
    long  last_reported_end;
    long  chunk_delay_us;
} dl_t;
typedef struct { peer_t p; dl_t *dl; int idx; } worker_t;

static long read_chunk_delay_us(void) {
    const char *env = getenv(P2P_CHUNK_DELAY_ENV);
    if (!env || !*env) return 0;
    char *end = NULL;
    errno = 0;
    long val = strtol(env, &end, 10);
    if (errno != 0 || end == env || *end != '\0' || val <= 0) return 0;
    return val;
}

static int connect_peer(const char *ip, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { close(s); return -1; }
    struct timeval tv = {10, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { close(s); return -1; }
    return s;
}

static int get_chunk(int s, const char *name, long off, long len, char *buf) {
    char req[400], hdr[128]; long n;
    snprintf(req, sizeof req, "<GET %s %ld %ld>\n", name, off, len);
    if (send_all(s, req, strlen(req)) < 0) return -1;
    if (read_line(s, hdr, sizeof hdr) < 0) return -1;
    if (sscanf(hdr, "<GET succ %ld>", &n) != 1 || n != len) return -1;
    return recv_all(s, buf, (size_t)len);
}

static void *worker(void *arg) {
    worker_t *w = arg;
    dl_t *d = w->dl;
    const track_t *t = d->t;
    int s = connect_peer(w->p.ip, w->p.port);
    if (s < 0) { p2p_log("cannot connect to %s:%d, skipping (stale tracker entry)", w->p.ip, w->p.port); return NULL; }
    char buf[CHUNK_SIZE];

    for (;;) {
        int seg = -1; long st = 0, en = 0;
        pthread_mutex_lock(&d->lock);
        for (int i = 0; i < d->nseg; i++) {
            st = (long)i * SEGMENT_SIZE;
            en = st + SEGMENT_SIZE; if (en > t->size) en = t->size;

            if (!d->claimed[i] && w->p.start <= st && w->p.end >= en) { seg = i; d->claimed[i] = 1; break; }
        }
        pthread_mutex_unlock(&d->lock);
        if (seg < 0) break;

        p2p_log("downloading %ld to %ld bytes of %s from %s:%d", st, en, t->name, w->p.ip, w->p.port);
        int ok = 1;
        for (long off = st; off < en && ok; off += CHUNK_SIZE) {
            long len = (en - off < CHUNK_SIZE) ? en - off : CHUNK_SIZE;
            if (get_chunk(s, t->name, off, len, buf) < 0 ||
                pwrite(d->fd, buf, (size_t)len, off) != (ssize_t)len) {
                ok = 0;
            } else if (d->chunk_delay_us > 0) {
                usleep((useconds_t)d->chunk_delay_us);
            }
        }
        long report_end = 0;
        pthread_mutex_lock(&d->lock);
        if (ok) {
            d->done[seg] = 1;
            int i = 0;
            while (i < d->nseg && d->done[i]) i++;
            long contig_end = (long)i * SEGMENT_SIZE;
            if (contig_end > t->size) contig_end = t->size;
            if (contig_end > d->last_reported_end) {
                d->last_reported_end = contig_end;
                report_end = contig_end;
            }
        } else {
            d->claimed[seg] = 0;
        }
        pthread_mutex_unlock(&d->lock);
        if (!ok) { p2p_log("lost peer %s:%d mid-download", w->p.ip, w->p.port); break; }

        if (report_end > 0 && d->my_ip && d->my_ip[0] != '\0' && d->my_port > 0) {
            char umsg[512];
            char *reply = NULL;
            size_t rlen = 0;
            snprintf(umsg, sizeof(umsg), "<updatetracker %s 0 %ld %s %d>\n",
                     t->name, report_end, d->my_ip, d->my_port);
            if (tracker_request(umsg, &reply, &rlen) == 0) {
                free(reply);
            }
        }
    }
    close(s);
    return NULL;
}

static int count_missing(const dl_t *d) {
    int m = 0;
    for (int i = 0; i < d->nseg; i++) if (!d->done[i]) m++;
    return m;
}

int p2p_download(const char *track_path, const char *shared_dir, const char *my_ip, int my_port) {
    track_t t;
    if (parse_track(track_path, &t, my_ip, my_port) < 0 || !safe_name(t.name)) {
        p2p_log("cannot read tracker file %s", track_path); return -1;
    }
    if (t.npeers == 0) { p2p_log("no other peers are sharing %s right now", t.name); return -1; }
    qsort(t.peers, (size_t)t.npeers, sizeof(peer_t), newest_first);

    char out[512];
    snprintf(out, sizeof out, "%s/%s", shared_dir, t.name);
    int fd = open(out, O_RDWR | O_CREAT, 0644);
    if (fd < 0 || ftruncate(fd, t.size) < 0) { p2p_log("cannot create %s", out); return -1; }

    dl_t d;
    pthread_mutex_init(&d.lock, NULL);
    d.nseg = (int)((t.size + SEGMENT_SIZE - 1) / SEGMENT_SIZE);
    d.claimed = calloc((size_t)d.nseg + 1, 1);
    d.done = calloc((size_t)d.nseg + 1, 1);
    d.t = &t; d.fd = fd;
    d.my_ip = my_ip;
    d.my_port = my_port;
    d.last_reported_end = 0;
    d.chunk_delay_us = read_chunk_delay_us();
    p2p_log("starting download of %s (%ld bytes) from %d peer(s)", t.name, t.size, t.npeers);

    for (int pass = 0; pass < 10 && count_missing(&d) > 0; pass++) {
        if (pass > 0) {
            sleep(2);
            track_t refreshed;
            if (parse_track(track_path, &refreshed, my_ip, my_port) == 0 && refreshed.npeers > 0) {
                qsort(refreshed.peers, (size_t)refreshed.npeers, sizeof(peer_t), newest_first);
                t = refreshed;
            }
        }
        pthread_t th[MAX_PEERS]; worker_t w[MAX_PEERS];
        for (int i = 0; i < t.npeers; i++) {
            w[i].p = t.peers[i]; w[i].dl = &d; w[i].idx = i;
            pthread_create(&th[i], NULL, worker, &w[i]);
        }
        for (int i = 0; i < t.npeers; i++) pthread_join(th[i], NULL);
    }
    close(fd);

    int missing = count_missing(&d);
    free(d.claimed); free(d.done);
    pthread_mutex_destroy(&d.lock);
    if (missing) { p2p_log("download of %s INCOMPLETE, %d segment(s) missing", t.name, missing); return -1; }

    FILE *f = fopen(out, "rb");
    long got = -1;
    if (f) { fseek(f, 0, SEEK_END); got = ftell(f); fclose(f); }
    if (got != t.size) { p2p_log("size mismatch for %s (%ld vs %ld)", t.name, got, t.size); return -1; }

    p2p_log("File %s download complete", t.name);
    return 0;
}
