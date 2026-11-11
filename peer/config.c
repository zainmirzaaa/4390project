#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"

struct Config cfg;

int load_config(const char *filename) {
    FILE *f = fopen(filename, "r");
    if (!f) {
        perror("Failed to open config file");
        return -1;
    }

    char line[LINE_LEN];
    while (fgets(line, sizeof(line), f)) {
        char key[64], value[LINE_LEN];
        if (sscanf(line, "%63[^=]=%255[^\n]", key, value) == 2) {
            if (strcmp(key, "TRACKER_IP") == 0) strcpy(cfg.tracker_ip, value);
            else if (strcmp(key, "TRACKER_PORT") == 0) cfg.tracker_port = atoi(value);
            else if (strcmp(key, "MY_IP") == 0) strcpy(cfg.my_ip, value);
            else if (strcmp(key, "LISTEN_PORT") == 0) cfg.listen_port = atoi(value);
            else if (strcmp(key, "SHARED_DIR") == 0) strcpy(cfg.shared_dir, value);
        }
    }
    fclose(f);
    return 0;
}
