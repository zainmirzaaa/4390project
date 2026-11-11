#ifndef CONFIG_H
#define CONFIG_H

#define LINE_LEN 256
#define CACHE_DIR "cache"

struct Config {
    char tracker_ip[64];
    int tracker_port;
    char my_ip[64];
    int listen_port;
    char shared_dir[LINE_LEN];
};

void cmd_list(void);
int cmd_get(const char *name);
void cmd_createtracker(char **t, int nt);
void cmd_updatetracker(char **t, int nt);
extern struct Config cfg;

int load_config(const char *filename);

#endif
