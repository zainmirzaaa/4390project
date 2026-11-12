/* p2p_client.c - downloads a file from several peers at once.
 *
 * Strategy (from the project spec):
 *   1. split the file into segments
 *   2. segments are chosen sequentially
 *   3. the peer with the newest timestamp is contacted first
 *   4. one thread per peer, each requesting different segments in 1024-byte chunks
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "p2p_util.h"
#include "p2p.h"

typedef struct { char ip[64]; int port; long start, end, ts; } peer_t;
typedef struct { char name[256]; long size; peer_t peers[MAX_PEERS]; int npeers; } track_t;

/* ---------- tracker file parsing ---------- */
static int parse_track(const char *path, track_t *t, const char *my_ip, int my_port) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    memset(t, 0, sizeof *t);
    char ln[512];
    while (fgets(ln, sizeof ln, f)) {
        if (ln[0] == '#') continue;                              /* comments are ignored */
        if (!strncmp(ln, "Filename:", 9))      sscanf(ln + 9, "%255s", t->name);
        else if (!strncmp(ln, "Filesize:", 9)) t->size = atol(ln + 9);
        else if (ln[0] >= '0' && ln[0] <= '9' && t->npeers < MAX_PEERS) {
            peer_t p;                                            /* ip:port:start:end:timestamp */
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

/* ---------- state shared by the download threads of ONE download ---------- */
typedef struct {
    pthread_mutex_t lock;       /* protects claimed[] and done[] */
    char *claimed, *done;       /* one flag per segment */
    int   nseg;
    const track_t *t;
    int   fd;                   /* output file, written with pwrite() so threads don't collide */
} dl_t;
typedef struct { peer_t p; dl_t *dl; int idx; } worker_t;

static int connect_peer(const char *ip, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { close(s); return -1; }
    struct timeval tv = {10, 0};                 /* never hang on a dead peer */
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { close(s); return -1; }
    return s;
}

/* Ask one peer for one chunk (<= 1024 bytes). 0 = ok, -1 = failure */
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
        int first = (w->idx * d->nseg) / t->npeers;        /* threads start in different places */
        pthread_mutex_lock(&d->lock);
        for (int k = 0; k < d->nseg; k++) {
            int i = (first + k) % d->nseg;
            st = (long)i * SEGMENT_SIZE;
            en = st + SEGMENT_SIZE; if (en > t->size) en = t->size;
            /* only take a segment this peer actually has */
            if (!d->claimed[i] && w->p.start <= st && w->p.end >= en) { seg = i; d->claimed[i] = 1; break; }
        }
        pthread_mutex_unlock(&d->lock);
        if (seg < 0) break;                                /* nothing left for this peer */

        p2p_log("downloading %ld to %ld bytes of %s from %s:%d", st, en, t->name, w->p.ip, w->p.port);
        int ok = 1;
        for (long off = st; off < en && ok; off += CHUNK_SIZE) {
            long len = (en - off < CHUNK_SIZE) ? en - off : CHUNK_SIZE;
            if (get_chunk(s, t->name, off, len, buf) < 0 ||
                pwrite(d->fd, buf, (size_t)len, off) != (ssize_t)len) ok = 0;
        }
        pthread_mutex_lock(&d->lock);
        if (ok) d->done[seg] = 1; else d->claimed[seg] = 0;   /* give a failed segment back */
        pthread_mutex_unlock(&d->lock);
        if (!ok) { p2p_log("lost peer %s:%d mid-download", w->p.ip, w->p.port); break; }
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
    p2p_log("starting download of %s (%ld bytes) from %d peer(s)", t.name, t.size, t.npeers);

    for (int pass = 0; pass < 3 && count_missing(&d) > 0; pass++) {   /* retry if some peers dropped */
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

    /* final sanity check: the file on disk must be exactly the advertised size */
    FILE *f = fopen(out, "rb");
    long got = -1;
    if (f) { fseek(f, 0, SEEK_END); got = ftell(f); fclose(f); }
    if (got != t.size) { p2p_log("size mismatch for %s (%ld vs %ld)", t.name, got, t.size); return -1; }

    p2p_log("File %s download complete", t.name);
    return 0;
}
