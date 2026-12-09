#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>

#define LINE_LEN 256
#define CACHE_DIR "cache"
#define DEFAULT_UPDATE_INTERVAL 900
#define DEFAULT_CLIENT_CFG "clientThreadConfig.cfg"
#define DEFAULT_SERVER_CFG "serverThreadConfig.cfg"

struct Config {
    char tracker_ip[64];
    int tracker_port;
    int update_interval;
    char my_ip[64];
    int listen_port;
    char shared_dir[LINE_LEN];
};

void cmd_list(void);
int cmd_get(const char *name);
void cmd_createtracker(char **t, int nt);
void cmd_updatetracker(char **t, int nt);
extern struct Config cfg;

void detect_local_ip(const char *tracker_ip, int tracker_port, char *out_ip, size_t size);
int load_config(const char *client_cfg, const char *server_cfg);

#endif
