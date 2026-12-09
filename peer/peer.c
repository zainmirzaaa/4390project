#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "commands.h"
#include "config.h"
#include "md5util.h"
#include "net.h"
#include "p2p.h"
#include "p2p_util.h"

#define MAX_ARGS 16

static volatile sig_atomic_t g_running = 1;
static pthread_mutex_t g_dl_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_cache_dir[512];

static void handle_sigint(int sig) {
    (void)sig;
    g_running = 0;
}

static int ends_with(const char *s, const char *suffix) {
    size_t ls = strlen(s), lx = strlen(suffix);
    return ls >= lx && strcmp(s + ls - lx, suffix) == 0;
}

static int ensure_dir(const char *path) {
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "Cannot create directory '%s': %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

static const char *find_last(const char *hay, const char *needle) {
    const char *p = NULL, *q = hay;
    while ((q = strstr(q, needle)) != NULL) {
        p = q;
        q++;
    }
    return p;
}

static int cache_track_path(const char *filename, char *out, size_t size) {
    int n;
    if (ends_with(filename, ".track")) {
        n = snprintf(out, size, "%s/%s", g_cache_dir, filename);
    } else {
        n = snprintf(out, size, "%s/%s.track", g_cache_dir, filename);
    }
    return (n > 0 && (size_t)n < size) ? 0 : -1;
}

static int parse_track_header(const char *track_path, char *out_name, size_t name_sz,
                              long long *out_size, char *out_md5, size_t md5_sz) {
    FILE *f = fopen(track_path, "r");
    if (!f) return -1;
    out_name[0] = '\0';
    *out_size = -1;
    if (out_md5 && md5_sz > 0) out_md5[0] = '\0';
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "Filename:", 9) == 0) {
            sscanf(line + 9, "%255s", out_name);
        } else if (strncmp(line, "Filesize:", 9) == 0) {
            *out_size = atoll(line + 9);
        } else if (out_md5 && md5_sz >= 33 && strncmp(line, "MD5:", 4) == 0) {
            sscanf(line + 4, "%32s", out_md5);
        }
    }
    fclose(f);
    if (out_name[0] == '\0' || *out_size < 0 || strlen(out_name) >= name_sz) {
        return -1;
    }
    return 0;
}

static int fetch_and_cache_track(const char *filename, char *out_track_path, size_t path_sz) {
    char trackname[264];
    if (ends_with(filename, ".track")) {
        snprintf(trackname, sizeof(trackname), "%s", filename);
    } else {
        snprintf(trackname, sizeof(trackname), "%s.track", filename);
    }

    char msg[320];
    snprintf(msg, sizeof(msg), "<GET %s >\n", trackname);

    char *reply = NULL;
    size_t rlen = 0;
    if (tracker_request(msg, &reply, &rlen) != 0 || !reply) {
        return -1;
    }

    const char *body = NULL;
    static const char BEGIN1[] = "<REP GET BEGIN>\n";
    static const char BEGIN2[] = "<REP BEGIN GET>\n";
    if (strncmp(reply, BEGIN1, sizeof(BEGIN1) - 1) == 0) {
        body = reply + sizeof(BEGIN1) - 1;
    } else if (strncmp(reply, BEGIN2, sizeof(BEGIN2) - 1) == 0) {
        body = reply + sizeof(BEGIN2) - 1;
    } else {
        free(reply);
        return -1;
    }

    static const char ENDTAG[] = "<REP GET END ";
    const char *end = find_last(body, ENDTAG);
    if (!end) {
        free(reply);
        return -1;
    }

    char want[64] = {0};
    const char *m = end + sizeof(ENDTAG) - 1;
    size_t k = 0;
    while (m[k] && m[k] != '>' && !isspace((unsigned char)m[k]) && k < sizeof(want) - 1) {
        want[k] = m[k];
        k++;
    }

    size_t body_len = (size_t)(end - body);
    char got[33];
    if (strlen(want) != 32 || md5_buf((const unsigned char *)body, body_len, got) != 0 ||
        strcasecmp(got, want) != 0) {
        p2p_log("MD5 mismatch for %s", trackname);
        free(reply);
        return -1;
    }

    if (cache_track_path(trackname, out_track_path, path_sz) != 0) {
        free(reply);
        return -1;
    }

    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", out_track_path);
    FILE *f = fopen(tmp, "wb");
    if (!f || fwrite(body, 1, body_len, f) != body_len || fclose(f) != 0 ||
        rename(tmp, out_track_path) != 0) {
        if (f) fclose(f);
        remove(tmp);
        free(reply);
        return -1;
    }

    free(reply);
    return 0;
}

static int file_is_complete_in_shared(const char *filename, long long expected_size, const char *expected_md5) {
    char path[512];
    if (shared_path(filename, path, sizeof(path)) != 0) {
        return 0;
    }
    char cpath[512];
    if (cache_track_path(filename, cpath, sizeof(cpath)) == 0 && access(cpath, F_OK) == 0) {
        return 0;
    }
    char md5[33];
    long long sz = -1;
    if (md5_file(path, md5, &sz) != 0) {
        return 0;
    }
    if (expected_size >= 0 && sz != expected_size) {
        return 0;
    }
    if (expected_md5 && expected_md5[0] != '\0' && strcasecmp(md5, expected_md5) != 0) {
        return 0;
    }
    return 1;
}

static void resume_cached_tracks(void) {
    DIR *dir = opendir(g_cache_dir);
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && g_running) {
        if (!ends_with(ent->d_name, ".track")) continue;

        char tpath[512];
        if (snprintf(tpath, sizeof(tpath), "%s/%s", g_cache_dir, ent->d_name) >= (int)sizeof(tpath)) {
            continue;
        }

        char fname[256], expected_md5[33];
        long long fsize = -1;
        if (parse_track_header(tpath, fname, sizeof(fname), &fsize,
                               expected_md5, sizeof(expected_md5)) != 0) {
            continue;
        }

        char spath[512];
        if (shared_path(fname, spath, sizeof(spath)) != 0) continue;

        char got_md5[33];
        long long got_sz = -1;
        if (expected_md5[0] != '\0' &&
            md5_file(spath, got_md5, &got_sz) == 0 &&
            strcasecmp(got_md5, expected_md5) == 0) {
            unlink(tpath);
            continue;
        }

        p2p_log("Resuming incomplete download: %s", fname);
        if (p2p_download(tpath, cfg.shared_dir, cfg.my_ip, cfg.listen_port) == 0) {
            unlink(tpath);
        }
    }
    closedir(dir);
}

static void register_initial_seeds(void) {
    DIR *dir = opendir(cfg.shared_dir);
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strcmp(name, ".cache") == 0) {
            continue;
        }
        if (ends_with(name, ".track")) continue;

        char cpath[512];
        if (cache_track_path(name, cpath, sizeof(cpath)) == 0 && access(cpath, F_OK) == 0) {
            continue;
        }

        char fpath[512];
        if (shared_path(name, fpath, sizeof(fpath)) != 0) continue;

        char md5[33];
        long long sz = 0;
        if (md5_file(fpath, md5, &sz) != 0) continue;

        char msg[1024];
        snprintf(msg, sizeof(msg), "<createtracker %s %lld auto_shared %s %s %d>\n",
                 name, sz, md5, cfg.my_ip, cfg.listen_port);

        char *reply = NULL;
        size_t rlen = 0;
        if (tracker_request(msg, &reply, &rlen) == 0 && reply) {
            if (strstr(reply, "<createtracker succ>")) {
                p2p_log("createtracker %s (%lld bytes)", name, sz);
            }
            free(reply);
        }
    }
    closedir(dir);
}

static void *periodic_updater_thread(void *arg) {
    (void)arg;
    while (g_running) {
        int interval = cfg.update_interval > 0 ? cfg.update_interval : DEFAULT_UPDATE_INTERVAL;
        for (int s = 0; s < interval && g_running; s++) {
            sleep(1);
        }
        if (!g_running) break;

        DIR *sdir = opendir(cfg.shared_dir);
        if (sdir) {
            struct dirent *ent;
            while ((ent = readdir(sdir)) != NULL && g_running) {
                const char *name = ent->d_name;
                if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
                    strcmp(name, ".cache") == 0 || ends_with(name, ".track")) {
                    continue;
                }
                char cpath[512];
                if (cache_track_path(name, cpath, sizeof(cpath)) == 0 && access(cpath, F_OK) == 0) {
                    continue;
                }
                char fpath[512];
                struct stat st;
                if (shared_path(name, fpath, sizeof(fpath)) == 0 &&
                    stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
                    char msg[512];
                    char *reply = NULL;
                    size_t rlen = 0;
                    snprintf(msg, sizeof(msg), "<updatetracker %s 0 %lld %s %d>\n",
                             name, (long long)st.st_size, cfg.my_ip, cfg.listen_port);
                    if (tracker_request(msg, &reply, &rlen) == 0) {
                        free(reply);
                    }
                }
            }
            closedir(sdir);
        }

        pthread_mutex_lock(&g_dl_lock);
        DIR *cdir = opendir(g_cache_dir);
        if (cdir) {
            struct dirent *ent;
            while ((ent = readdir(cdir)) != NULL && g_running) {
                if (!ends_with(ent->d_name, ".track")) continue;
                char tpath[512];
                fetch_and_cache_track(ent->d_name, tpath, sizeof(tpath));
            }
            closedir(cdir);
        }
        pthread_mutex_unlock(&g_dl_lock);
    }
    return NULL;
}

/* One file from the tracker's LIST reply */
typedef struct { char name[256]; long long size; char md5[64]; } listed_t;

/* qsort comparator: smaller files first. */
static int smallest_first(const void *a, const void *b) {
    long long x = ((const listed_t *)a)->size, y = ((const listed_t *)b)->size;
    return (x > y) - (x < y);
}

/*
 * Auto mode: ask the tracker for the file list (LIST), then GET every file we
 * don't have yet and download it. Smaller files go first so a quick file is
 * never stuck waiting behind a big one.
 */
static void auto_discover_and_download(void) {
    char *reply = NULL;
    size_t rlen = 0;
    p2p_log("List");
    if (tracker_request("<REQ LIST>\n", &reply, &rlen) != 0 || !reply) {
        return;
    }

    listed_t files[64];
    int nfiles = 0;
    char *save = NULL;
    for (char *line = strtok_r(reply, "\r\n", &save);
         line && nfiles < 64;
         line = strtok_r(NULL, "\r\n", &save)) {
        if (line[0] != '<' || strncmp(line, "<REP LIST", 9) == 0) continue;
        int idx = 0;
        listed_t *f = &files[nfiles];
        if (sscanf(line, "<%d %255s %lld %63[^>]>", &idx, f->name, &f->size, f->md5) == 4 &&
            safe_name(f->name)) {
            nfiles++;
        }
    }
    free(reply);
    qsort(files, (size_t)nfiles, sizeof(listed_t), smallest_first);

    for (int i = 0; i < nfiles && g_running; i++) {
        listed_t *f = &files[i];
        if (file_is_complete_in_shared(f->name, f->size, f->md5)) continue;

        p2p_log("Get %s", f->name);
        char tpath[512];
        if (fetch_and_cache_track(f->name, tpath, sizeof(tpath)) != 0) {
            continue;
        }

        if (p2p_download(tpath, cfg.shared_dir, cfg.my_ip, cfg.listen_port) == 0) {
            /* verify the whole file against the MD5 from the tracker */
            char spath[512], got_md5[33];
            long long got_sz = -1;
            if (shared_path(f->name, spath, sizeof(spath)) == 0 &&
                md5_file(spath, got_md5, &got_sz) == 0 &&
                strcasecmp(got_md5, f->md5) == 0) {
                p2p_log("%s verified (MD5 %s)", f->name, got_md5);
                unlink(tpath);   /* spec: delete the cached tracker file once the download is complete */
            } else {
                p2p_log("MD5 verification failed for %s", f->name);
            }
        }
    }
}

static int run_manual_command(int argc, char **argv, int start_idx) {
    char msg[2048];
    size_t pos = 0;
    int has_brackets = (argv[start_idx][0] == '<');
    if (!has_brackets) {
        msg[pos++] = '<';
    }
    for (int i = start_idx; i < argc; i++) {
        int n = snprintf(msg + pos, sizeof(msg) - pos, "%s%s",
                         (i > start_idx) ? " " : "", argv[i]);
        if (n < 0 || pos + (size_t)n >= sizeof(msg) - 3) {
            fprintf(stderr, "Command too long\n");
            return 1;
        }
        pos += (size_t)n;
    }
    if (!has_brackets && (pos == 0 || msg[pos - 1] != '>')) {
        msg[pos++] = '>';
    }
    msg[pos++] = '\n';
    msg[pos] = '\0';

    char *reply = NULL;
    size_t rlen = 0;
    if (tracker_request(msg, &reply, &rlen) != 0 || !reply) {
        return 1;
    }
    printf("%s", reply);
    free(reply);
    return 0;
}

static void run_interactive_repl(void) {
    char line[1024];
    char *args[MAX_ARGS];

    while (g_running) {
        printf("\nPeer> ");
        if (!fgets(line, sizeof(line), stdin)) {
            break;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (strlen(line) == 0) continue;

        int nt = 0;
        char *token = strtok(line, " ");
        while (token && nt < MAX_ARGS) {
            args[nt++] = token;
            token = strtok(NULL, " ");
        }
        if (nt == 0) continue;

        if (strcmp(args[0], "LIST") == 0 ||
            (strcmp(args[0], "REQ") == 0 && nt >= 2 && strcmp(args[1], "LIST") == 0)) {
            cmd_list();
        } else if (strcmp(args[0], "GET") == 0) {
            if (nt < 2) printf("Usage: GET <filename>\n");
            else cmd_get(args[1]);
        } else if (strcmp(args[0], "createtracker") == 0) {
            cmd_createtracker(args, nt);
        } else if (strcmp(args[0], "updatetracker") == 0) {
            cmd_updatetracker(args, nt);
        } else if (strcmp(args[0], "quit") == 0 || strcmp(args[0], "exit") == 0) {
            printf("Shutting down peer...\n");
            break;
        } else {
            printf("Unknown command: %s\n", args[0]);
            printf("Available: LIST, GET <file>, createtracker <file>, updatetracker <file>, quit\n");
        }
    }
}

int main(int argc, char **argv) {
    const char *client_cfg = DEFAULT_CLIENT_CFG;
    const char *server_cfg = DEFAULT_SERVER_CFG;
    const char *peer_id_arg = NULL;
    int auto_mode = 0;
    int leech_mode = 0;
    int seed_mode = 0;
    int cmd_start = -1;

    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--client") == 0) && i + 1 < argc) {
            client_cfg = argv[++i];
        } else if ((strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--server") == 0) && i + 1 < argc) {
            server_cfg = argv[++i];
        } else if (strcmp(argv[i], "--id") == 0 && i + 1 < argc) {
            peer_id_arg = argv[++i];
        } else if (strcmp(argv[i], "--auto") == 0) {
            auto_mode = 1;
        } else if (strcmp(argv[i], "--leech") == 0) {
            leech_mode = 1;
        } else if (strcmp(argv[i], "--seed") == 0) {
            seed_mode = 1;
        } else {
            cmd_start = i;
            break;
        }
    }

    if (load_config(client_cfg, server_cfg) != 0) {
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, handle_sigint);
    net_init(cfg.tracker_ip, cfg.tracker_port, cfg.shared_dir);

    if (cmd_start != -1) {
        return run_manual_command(argc, argv, cmd_start);
    }

    if (ensure_dir(cfg.shared_dir) != 0) {
        return 1;
    }
    snprintf(g_cache_dir, sizeof(g_cache_dir), "%s/.cache", cfg.shared_dir);
    if (ensure_dir(g_cache_dir) != 0) {
        return 1;
    }

    char id[64];
    if (peer_id_arg && *peer_id_arg) {
        snprintf(id, sizeof(id), "%s", peer_id_arg);
    } else {
        snprintf(id, sizeof(id), "peer-%d", cfg.listen_port);
    }
    p2p_set_id(id);

    printf("Loaded config:\n"
           "  tracker_ip      = %s\n"
           "  tracker_port    = %d\n"
           "  update_interval = %d\n"
           "  listen_port     = %d\n"
           "  shared_dir      = %s\n"
           "  my_ip           = %s\n",
           cfg.tracker_ip, cfg.tracker_port, cfg.update_interval,
           cfg.listen_port, cfg.shared_dir, cfg.my_ip);

    if (p2p_start_server(cfg.listen_port, cfg.shared_dir) != 0) {
        fprintf(stderr, "Cannot start listening thread\n");
        return 1;
    }

    if (seed_mode) {
        register_initial_seeds();
        pthread_t updater_th;
        if (pthread_create(&updater_th, NULL, periodic_updater_thread, NULL) == 0) {
            pthread_detach(updater_th);
        }
        while (g_running) {
            sleep(1);
        }
    } else if (auto_mode || leech_mode) {
        resume_cached_tracks();
        if (auto_mode) {
            register_initial_seeds();
        }

        pthread_t updater_th;
        if (pthread_create(&updater_th, NULL, periodic_updater_thread, NULL) == 0) {
            pthread_detach(updater_th);
        }

        while (g_running) {
            auto_discover_and_download();
            for (int s = 0; s < 5 && g_running; s++) {
                sleep(1);
            }
        }
    } else {
        run_interactive_repl();
    }

    return 0;
}
