/*
 * p2p_client.c - downloads a shared file from several peers at the same time.
 *
 * Download strategy (based on the project spec):
 *   1. The file is divided into fixed-size segments (SEGMENT_SIZE bytes).
 *   2. Segments are chosen sequentially. To keep peers from all holding the
 *      same first part of a file, each peer starts at a different point in the
 *      file (picked from its listen port) and walks forward, wrapping around.
 *      That way, if the seed dies, the other peers together still hold the
 *      whole file and can finish downloading from each other.
 *   3. One worker thread per remote peer. Workers for the peer with the newest
 *      timestamp are started first. Every segment is fetched in chunks of at
 *      most CHUNK_SIZE (1024) bytes and written straight to its place in the file.
 *   4. After every completed segment the peer sends updatetracker so other peers
 *      can start downloading that part from it.
 *
 * The tracker file in the local cache is refreshed by the peer's periodic
 * updater thread, so while a download runs we re-read it every couple of
 * seconds and start workers for new peers that showed up (or peers that now
 * have more of the file). Peers that cannot be reached are skipped for a while.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include "net.h"
#include "p2p_util.h"
#include "p2p.h"

#define REFRESH_SECONDS     2    /* how often we re-read the tracker file during a download */
#define BACKOFF_SECONDS     10   /* how long to skip a peer we could not connect to */
#define DOWNLOAD_TIMEOUT    600  /* give up on one download attempt after this many seconds */
#define MAX_PROGRESS_FILES  16   /* files whose progress we remember between attempts */
#define REREPORT_SECONDS    5    /* re-send our range this often even if it hasn't grown */

/* One peer line from a tracker file: ip:port:start:end:timestamp */
typedef struct { char ip[64]; int port; long start, end, ts; } peer_t;

/* Parsed tracker file */
typedef struct { char name[256]; long size; peer_t peers[MAX_PEERS]; int npeers; } track_t;

/* ------------------------------------------------------------------------- */
/* Progress kept per file for the lifetime of the process, so a retry after a */
/* failed attempt continues where it left off instead of starting over.      */
/* ------------------------------------------------------------------------- */
typedef struct { char name[256]; long size; int nseg; char *done; } progress_t;

static progress_t g_progress[MAX_PROGRESS_FILES];
static pthread_mutex_t g_progress_lock = PTHREAD_MUTEX_INITIALIZER;

/* Find (or create) the "segments done" table for a file. */
static char *progress_for(const char *name, long size, int nseg)
{
    char *done = NULL;
    pthread_mutex_lock(&g_progress_lock);
    for (int i = 0; i < MAX_PROGRESS_FILES; i++) {
        if (g_progress[i].done && strcmp(g_progress[i].name, name) == 0 &&
            g_progress[i].size == size) {
            done = g_progress[i].done;
            break;
        }
    }
    for (int i = 0; !done && i < MAX_PROGRESS_FILES; i++) {
        if (!g_progress[i].done) {
            snprintf(g_progress[i].name, sizeof g_progress[i].name, "%s", name);
            g_progress[i].size = size;
            g_progress[i].nseg = nseg;
            g_progress[i].done = calloc((size_t)nseg + 1, 1);
            done = g_progress[i].done;
        }
    }
    pthread_mutex_unlock(&g_progress_lock);
    return done;
}

/* Read a tracker file. Our own entry is skipped (we don't download from ourselves). */
static int parse_track(const char *path, track_t *t, const char *my_ip, int my_port)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    memset(t, 0, sizeof *t);
    char ln[512];
    while (fgets(ln, sizeof ln, f)) {
        if (ln[0] == '#') continue;                      /* comments are ignored */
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

/* qsort comparator: newest timestamp first (spec: pick the peer with the newest timestamp) */
static int newest_first(const void *a, const void *b)
{
    long x = ((const peer_t *)a)->ts, y = ((const peer_t *)b)->ts;
    return (y > x) - (y < x);
}

/* Optional delay after every chunk (microseconds), read from P2P_CHUNK_DELAY_US.
 * Used for the demo so the large file takes over 80 seconds to download. */
static long read_chunk_delay_us(void)
{
    const char *env = getenv(P2P_CHUNK_DELAY_ENV);
    if (!env || !*env) return 0;
    char *end = NULL;
    errno = 0;
    long val = strtol(env, &end, 10);
    if (errno != 0 || end == env || *end != '\0' || val <= 0) return 0;
    return val;
}

/* ------------------------------------------------------------------------- */
/* State shared by all worker threads of one download                        */
/* ------------------------------------------------------------------------- */
typedef struct {
    pthread_mutex_t lock;       /* protects everything below */
    char *claimed;              /* segment is being downloaded by some worker */
    char *done;                 /* segment finished (shared with g_progress) */
    int   nseg;                 /* number of segments in the file */
    int   first_seg;            /* where this peer starts in the file */
    long  size;                 /* file size in bytes */
    char  name[256];            /* file name */
    int   fd;                   /* output file */
    const char *my_ip;
    int   my_port;
    long  reported_start, reported_end; /* last range we sent in updatetracker */
    time_t reported_at;                 /* when we last sent it */
    long  chunk_delay_us;       /* demo slowdown: minimum time between chunks for this download */
    struct timespec next_chunk; /* earliest time the next chunk may be fetched (shared by all workers) */
} dl_t;

/* Bookkeeping for one running worker thread (so the main loop can join it) */
struct running;

/* One worker = one connection to one remote peer */
typedef struct { peer_t p; dl_t *dl; struct running *run; } worker_t;

/* Running worker: finished/failed are set by the worker (under dl_t.lock) */
typedef struct running { pthread_t th; struct slot *slot; int used, finished, failed; } running_t;

/* Remember which peers already have a running worker and which ones failed */
typedef struct slot { char ip[64]; int port; int running; time_t retry_after; } slot_t;
static slot_t *find_slot(slot_t *slots, int *nslots, const char *ip, int port)
{
    for (int i = 0; i < *nslots; i++)
        if (slots[i].port == port && strcmp(slots[i].ip, ip) == 0) return &slots[i];
    if (*nslots >= MAX_PEERS) return NULL;
    slot_t *s = &slots[(*nslots)++];
    memset(s, 0, sizeof *s);
    snprintf(s->ip, sizeof s->ip, "%s", ip);
    s->port = port;
    return s;
}

/*
 * Demo slowdown. The delay is a limit for the whole download, shared by all
 * workers, so downloading from more peers doesn't make the file arrive faster.
 * Each worker reserves the next time slot, then sleeps until it.
 */
static void pace_chunk(dl_t *d)
{
    if (d->chunk_delay_us <= 0) return;
    struct timespec now, slot;
    clock_gettime(CLOCK_MONOTONIC, &now);
    pthread_mutex_lock(&d->lock);
    if (d->next_chunk.tv_sec < now.tv_sec ||
        (d->next_chunk.tv_sec == now.tv_sec && d->next_chunk.tv_nsec < now.tv_nsec))
        d->next_chunk = now;
    slot = d->next_chunk;
    d->next_chunk.tv_nsec += d->chunk_delay_us * 1000L;
    d->next_chunk.tv_sec += d->next_chunk.tv_nsec / 1000000000L;
    d->next_chunk.tv_nsec %= 1000000000L;
    pthread_mutex_unlock(&d->lock);
    long wait_us = (slot.tv_sec - now.tv_sec) * 1000000L + (slot.tv_nsec - now.tv_nsec) / 1000L;
    if (wait_us > 0) usleep((useconds_t)wait_us);
}

static int connect_peer(const char *ip, int port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { close(s); return -1; }
    struct timeval tv = {10, 0};                     /* never hang forever on a dead peer */
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    /* Send each small request right away. Without this, Nagle's algorithm plus
     * delayed ACKs add ~40 ms to every 1 KB chunk. */
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { close(s); return -1; }
    return s;
}

/* Ask a peer for one chunk (at most 1024 bytes). 0 = ok, -1 = failure */
static int get_chunk(int s, const char *name, long off, long len, char *buf)
{
    char req[400], hdr[128]; long n;
    snprintf(req, sizeof req, "<GET %s %ld %ld>\n", name, off, len);
    if (send_all(s, req, strlen(req)) < 0) return -1;
    if (read_line(s, hdr, sizeof hdr) < 0) return -1;
    if (sscanf(hdr, "<GET succ %ld>", &n) != 1 || n != len) return -1;
    return recv_all(s, buf, (size_t)len);
}

/*
 * Work out which byte range to advertise to the tracker. The tracker file
 * format allows one range per peer, so we report the longest run of finished
 * segments starting at our first segment. Once the whole file is done we
 * report 0..size.
 */
static int range_to_report(dl_t *d, long *start, long *end)
{
    int all = 1;
    for (int i = 0; i < d->nseg; i++) if (!d->done[i]) { all = 0; break; }
    if (all) { *start = 0; *end = d->size; }
    else {
        int i = d->first_seg;
        while (i < d->nseg && d->done[i]) i++;
        if (i == d->first_seg) return 0;            /* nothing finished from our start yet */
        *start = (long)d->first_seg * SEGMENT_SIZE;
        *end = (long)i * SEGMENT_SIZE;
        if (*end > d->size) *end = d->size;
    }
    /* skip if nothing changed, but re-send at least every REREPORT_SECONDS so the
     * tracker doesn't think we're dead while our range is waiting on one segment */
    time_t now = time(NULL);
    if (*start == d->reported_start && *end <= d->reported_end &&
        now - d->reported_at < REREPORT_SECONDS)
        return 0;
    d->reported_start = *start;
    d->reported_end = *end;
    d->reported_at = now;
    return 1;
}

/* Worker is done: record the result for the main loop and free our argument. */
static void *worker_exit(worker_t *w, int s, int failed)
{
    if (s >= 0) close(s);
    pthread_mutex_lock(&w->dl->lock);
    w->run->failed = failed;
    w->run->finished = 1;
    pthread_mutex_unlock(&w->dl->lock);
    free(w);
    return NULL;
}

/* Worker thread: keep taking segments this peer has until none are left.
 * It only connects once it has found a segment to fetch from this peer. */
static void *worker(void *arg)
{
    worker_t *w = arg;
    dl_t *d = w->dl;
    char buf[CHUNK_SIZE];
    int s = -1;

    for (;;) {
        /* claim the next free segment (walking forward from our start point)
         * that this peer actually has */
        int seg = -1; long st = 0, en = 0;
        pthread_mutex_lock(&d->lock);
        for (int k = 0; k < d->nseg; k++) {
            int i = (d->first_seg + k) % d->nseg;
            st = (long)i * SEGMENT_SIZE;
            en = st + SEGMENT_SIZE; if (en > d->size) en = d->size;
            if (!d->claimed[i] && !d->done[i] && w->p.start <= st && w->p.end >= en) {
                seg = i; d->claimed[i] = 1; break;
            }
        }
        pthread_mutex_unlock(&d->lock);
        if (seg < 0) return worker_exit(w, s, 0);   /* this peer has nothing else we need */

        if (s < 0 && (s = connect_peer(w->p.ip, w->p.port)) < 0) {
            p2p_log("cannot connect to %s %d, skipping (stale tracker entry)", w->p.ip, w->p.port);
            pthread_mutex_lock(&d->lock);
            d->claimed[seg] = 0;                     /* give the segment back */
            pthread_mutex_unlock(&d->lock);
            return worker_exit(w, -1, 1);
        }

        p2p_log("downloading %ld to %ld bytes of %s from %s %d", st, en, d->name, w->p.ip, w->p.port);
        int ok = 1;
        for (long off = st; off < en && ok; off += CHUNK_SIZE) {
            long len = (en - off < CHUNK_SIZE) ? en - off : CHUNK_SIZE;
            pace_chunk(d);
            if (get_chunk(s, d->name, off, len, buf) < 0 ||
                pwrite(d->fd, buf, (size_t)len, off) != (ssize_t)len)
                ok = 0;
        }

        long rs = 0, re = 0; int report = 0;
        pthread_mutex_lock(&d->lock);
        d->claimed[seg] = 0;
        if (ok) {
            d->done[seg] = 1;
            report = range_to_report(d, &rs, &re);
        }
        pthread_mutex_unlock(&d->lock);
        if (!ok) {                                   /* segment goes back to the pool for another peer */
            p2p_log("lost peer %s %d mid-download, segment %ld-%ld will be retried", w->p.ip, w->p.port, st, en);
            return worker_exit(w, s, 1);
        }

        /* spec: after each complete segment, tell the tracker we have this part */
        if (report && d->my_ip && d->my_ip[0] && d->my_port > 0) {
            char umsg[512], *reply = NULL; size_t rlen = 0;
            snprintf(umsg, sizeof umsg, "<updatetracker %s %ld %ld %s %d>\n",
                     d->name, rs, re, d->my_ip, d->my_port);
            if (tracker_request(umsg, &reply, &rlen) == 0) free(reply);
        }
    }
}

static int count_missing(dl_t *d)
{
    int m = 0;
    pthread_mutex_lock(&d->lock);
    for (int i = 0; i < d->nseg; i++) if (!d->done[i]) m++;
    pthread_mutex_unlock(&d->lock);
    return m;
}

int p2p_download(const char *track_path, const char *shared_dir, const char *my_ip, int my_port)
{
    track_t t;
    if (parse_track(track_path, &t, my_ip, my_port) < 0 || !safe_name(t.name)) {
        p2p_log("cannot read tracker file %s", track_path);
        return -1;
    }

    if (t.npeers == 0) {
        p2p_log("no other peers are sharing %s right now", t.name);
        return -1;
    }

    char out[512];
    snprintf(out, sizeof out, "%s/%s", shared_dir, t.name);
    int fd = open(out, O_RDWR | O_CREAT, 0644);
    if (fd < 0 || ftruncate(fd, t.size) < 0) {      /* reserve the full size; chunks are written in place */
        p2p_log("cannot create %s", out);
        if (fd >= 0) close(fd);
        return -1;
    }

    dl_t d;
    memset(&d, 0, sizeof d);
    pthread_mutex_init(&d.lock, NULL);
    d.nseg = (int)((t.size + SEGMENT_SIZE - 1) / SEGMENT_SIZE);
    if (d.nseg == 0) d.nseg = 1;
    d.claimed = calloc((size_t)d.nseg + 1, 1);
    d.done = progress_for(t.name, t.size, d.nseg);
    if (!d.claimed || !d.done) { close(fd); free(d.claimed); return -1; }
    /* spread peers across the file: each starts at a different segment */
    d.first_seg = (int)(((long)(my_port % SPREAD_SLOTS) * d.nseg) / SPREAD_SLOTS);
    d.size = t.size;
    snprintf(d.name, sizeof d.name, "%s", t.name);
    d.fd = fd;
    d.my_ip = my_ip;
    d.my_port = my_port;
    d.reported_start = d.reported_end = -1;
    d.chunk_delay_us = read_chunk_delay_us();

    p2p_log("starting download of %s (%ld bytes, %d segments) from %d peer(s)",
            t.name, t.size, d.nseg, t.npeers);

    slot_t slots[MAX_PEERS];
    int nslots = 0;
    running_t run[MAX_PEERS];
    memset(run, 0, sizeof run);
    time_t started = time(NULL);

    while (count_missing(&d) > 0 && time(NULL) - started < DOWNLOAD_TIMEOUT) {
        /* join workers that have finished; a failed peer is skipped for a while */
        time_t now = time(NULL);
        for (int i = 0; i < MAX_PEERS; i++) {
            pthread_mutex_lock(&d.lock);
            int fin = run[i].used && run[i].finished, failed = run[i].failed;
            pthread_mutex_unlock(&d.lock);
            if (!fin) continue;
            pthread_join(run[i].th, NULL);
            run[i].slot->running = 0;
            run[i].slot->retry_after = failed ? now + BACKOFF_SECONDS : 0;
            run[i].used = 0;
        }

        /* start a worker for every listed peer that has no worker running */
        qsort(t.peers, (size_t)t.npeers, sizeof(peer_t), newest_first);
        for (int i = 0; i < t.npeers; i++) {
            slot_t *s = find_slot(slots, &nslots, t.peers[i].ip, t.peers[i].port);
            if (!s || s->running || now < s->retry_after) continue;
            int r = 0;
            while (r < MAX_PEERS && run[r].used) r++;
            if (r == MAX_PEERS) break;
            worker_t *w = malloc(sizeof *w);
            if (!w) break;
            w->p = t.peers[i];
            w->dl = &d;
            w->run = &run[r];
            run[r].finished = run[r].failed = 0;
            run[r].slot = s;
            if (pthread_create(&run[r].th, NULL, worker, w) != 0) { free(w); continue; }
            run[r].used = 1;
            s->running = 1;
        }

        sleep(REFRESH_SECONDS);

        /* pick up peers that joined or that now have more of the file */
        track_t refreshed;
        if (parse_track(track_path, &refreshed, my_ip, my_port) == 0) t = refreshed;
    }

    /* stop: wait for workers still running (they exit once nothing is left) */
    for (int i = 0; i < MAX_PEERS; i++)
        if (run[i].used) pthread_join(run[i].th, NULL);
    close(fd);

    int missing = count_missing(&d);
    free(d.claimed);
    pthread_mutex_destroy(&d.lock);
    if (missing) {
        p2p_log("download of %s INCOMPLETE, %d segment(s) missing (will retry)", t.name, missing);
        return -1;
    }

    /* final check: file on disk must be the right size */
    FILE *f = fopen(out, "rb");
    long got = -1;
    if (f) { fseek(f, 0, SEEK_END); got = ftell(f); fclose(f); }
    if (got != t.size) { p2p_log("size mismatch for %s (%ld vs %ld)", t.name, got, t.size); return -1; }

    p2p_log("File %s download complete", t.name);
    return 0;
}