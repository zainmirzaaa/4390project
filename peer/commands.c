#include "common.h"
#include "config.h"
#include "md5util.h"
#include "net.h"
#include "commands.h"

void cmd_list(void)
{
    char *r; size_t n;
    if (tracker_request("<REQ LIST>\n", &r, &n) != 0) return;
    if (strncmp(r, "<REP LIST", 9) != 0 || !strstr(r, "<REP LIST END>"))
        fprintf(stderr, "Warning: malformed LIST reply\n");
    printf("%s", r);
    free(r);
}

static const char *find_last(const char *hay, const char *needle)
{
    const char *p = NULL, *q = hay;
    while ((q = strstr(q, needle)) != NULL) { p = q; q++; }
    return p;
}

int cmd_get(const char *name)
{
    char trackname[LINE_LEN], msg[LINE_LEN + 16], path[LINE_LEN + 16], tmp[LINE_LEN + 32];
    size_t nl = strlen(name);
    if (strchr(name, '/') || strstr(name, "..")) {
        fprintf(stderr, "Invalid file name\n");
        return -1;
    }
    if (nl >= 6 && strcmp(name + nl - 6, ".track") == 0)
        snprintf(trackname, sizeof trackname, "%s", name);
    else
        snprintf(trackname, sizeof trackname, "%s.track", name);

    snprintf(msg, sizeof msg, "<GET %s >\n", trackname);   /* spec shows the space */
    printf("Requesting %s from tracker...\n", trackname);

    char *r; size_t n;
    if (tracker_request(msg, &r, &n) != 0) return -1;

    static const char BEGIN[] = "<REP GET BEGIN>\n";
    static const char ENDTAG[] = "<REP GET END ";
    if (strncmp(r, BEGIN, sizeof BEGIN - 1) != 0) {
        printf("Tracker replied: %s", r);          
        free(r);
        return -1;
    }
    const char *body = r + sizeof BEGIN - 1;
    const char *end  = find_last(body, ENDTAG);
    if (!end) {
        fprintf(stderr, "GET reply has no END line (truncated?) - not saved\n");
        free(r);
        return -1;
    }

    char want[64] = {0};                             
    const char *m = end + sizeof ENDTAG - 1;
    size_t k = 0;
    while (m[k] && m[k] != '>' && !isspace((unsigned char)m[k]) && k < sizeof want - 1) {
        want[k] = m[k];
        k++;
    }
    size_t body_len = (size_t)(end - body);          
    char got[33];
    if (strlen(want) != 32 || md5_buf((const unsigned char *)body, body_len, got) != 0) {
        fprintf(stderr, "Could not read/compute MD5 - %s not saved\n", trackname);
        free(r);
        return -1;
    }
    if (strcasecmp(got, want) != 0) {
        fprintf(stderr, "MD5 MISMATCH for %s (expected %s, got %s) - discarded\n",
                trackname, want, got);
        free(r);
        return -1;
    }
    printf("MD5 OK for %s (%s)\n", trackname, got);

    if (mkdir(CACHE_DIR, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "Cannot create %s/: %s\n", CACHE_DIR, strerror(errno));
        free(r);
        return -1;
    }
    snprintf(path, sizeof path, "%s/%s", CACHE_DIR, trackname);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f || fwrite(body, 1, body_len, f) != body_len || fclose(f) != 0 ||
        rename(tmp, path) != 0) {
        fprintf(stderr, "Cannot save %s: %s\n", path, strerror(errno));
        free(r);
        return -1;
    }
    printf("Tracker file saved to %s\n", path);
    free(r);

    if (p2p_download(path, cfg.shared_dir, cfg.my_ip, cfg.listen_port) != 0)
        return -1;
    remove(path); 
    return 0;
}

static int tracker_createtracker(const char *fname, const char *size, const char *desc,
                                 const char *md5, const char *ip, const char *port)
{
    char msg[2048];
    snprintf(msg, sizeof msg, "<createtracker %s %s %s %s %s %s>\n",
             fname, size, desc, md5, ip, port);
    char *r; size_t n;
    if (tracker_request(msg, &r, &n) != 0) return -1;
    int rc = -1;
    if (strstr(r, "<createtracker succ>"))      rc = 0;
    else if (strstr(r, "<createtracker ferr>")) rc = 1;
    else if (strstr(r, "<createtracker fail>")) rc = 2;
    else fprintf(stderr, "Unexpected createtracker reply: %s", r);
    free(r);
    return rc;
}

int tracker_updatetracker(const char *fname, long long start, long long end,
                          const char *ip, int port)
{
    char msg[2048];
    snprintf(msg, sizeof msg, "<updatetracker %s %lld %lld %s %d>\n",
             fname, start, end, ip, port);
    char *r; size_t n;
    if (tracker_request(msg, &r, &n) != 0) return -1;
    int rc = -1;
    if (strstr(r, " succ>"))      rc = 0;
    else if (strstr(r, " ferr>")) rc = 1;
    else if (strstr(r, " fail>")) rc = 2;
    else fprintf(stderr, "Unexpected updatetracker reply: %s", r);
    free(r);
    return rc;
}

static void report(const char *cmd, const char *file, int rc)
{
    switch (rc) {
    case 0:  printf("%s %s: success\n", cmd, file); break;
    case 1:  printf("%s %s: tracker says %s\n", cmd, file,
                    strcmp(cmd, "createtracker") == 0 ? "tracker file already exists"
                                                      : "no such tracker file"); break;
    case 2:  printf("%s %s: tracker reported failure\n", cmd, file); break;
    default: printf("%s %s: no valid reply from tracker\n", cmd, file); break;
    }
}

void cmd_createtracker(char **t, int nt)
{
    if (nt == 7) {
        report("createtracker", t[1],
               tracker_createtracker(t[1], t[2], t[3], t[4], t[5], t[6]));
        return;
    }
    if (nt != 2 && nt != 3) {
        printf("usage: createtracker <file> [description]\n"
               "   or: createtracker <file> <size> <desc> <md5> <ip> <port>\n");
        return;
    }
    char path[LINE_LEN], md5[33], size[32], port[16];
    long long sz;
    if (shared_path(t[1], path, sizeof path) != 0) { printf("Invalid file name\n"); return; }
    if (md5_file(path, md5, &sz) != 0) {
        printf("Cannot read %s: %s\n", path, strerror(errno));
        return;
    }
    snprintf(size, sizeof size, "%lld", sz);
    snprintf(port, sizeof port, "%d", cfg.listen_port);
    report("createtracker", t[1],
           tracker_createtracker(t[1], size, nt == 3 ? t[2] : "no_description",
                                 md5, cfg.my_ip, port));
}

void cmd_updatetracker(char **t, int nt)
{
    if (nt == 6) {
        report("updatetracker", t[1],
               tracker_updatetracker(t[1], atoll(t[2]), atoll(t[3]), t[4], atoi(t[5])));
        return;
    }
    if (nt != 2) {
        printf("usage: updatetracker <file>\n"
               "   or: updatetracker <file> <start> <end> <ip> <port>\n");
        return;
    }
    struct stat st;
    char path[LINE_LEN];
    if (shared_path(t[1], path, sizeof path) != 0 || stat(path, &st) != 0) {
        printf("Cannot find %s in %s/\n", t[1], cfg.shared_dir);
        return;
    }
    report("updatetracker", t[1],
           tracker_updatetracker(t[1], 0, (long long)st.st_size, cfg.my_ip, cfg.listen_port));
}
