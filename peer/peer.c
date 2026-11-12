#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "commands.h"
#include "p2p.h"
#include <sys/stat.h>

#define MAX_ARGS 10

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <config_file>\n", argv[0]);
        return 1;
    }

    if (load_config(argv[1]) != 0) {
        return 1;
    }
    printf("Loaded config. Tracker at %s:%d\n", cfg.tracker_ip, cfg.tracker_port);

    char id[32];
    snprintf(id, sizeof id, "peer-%d", cfg.listen_port);
    p2p_set_id(id);
    mkdir(cfg.shared_dir, 0755); 
    if (p2p_start_server(cfg.listen_port, cfg.shared_dir) != 0) {
        fprintf(stderr, "Cannot start listening thread\n");
        return 1;
    }

    char line[1024];
    char *args[MAX_ARGS];

    while (1) {
        printf("\nPeer> ");
        if (!fgets(line, sizeof(line), stdin)) {
            break; // EOF (Ctrl+D)
        }

        // strip trailing newline
        line[strcspn(line, "\r\n")] = 0;
        if (strlen(line) == 0) continue;

        // tokenize input by spaces
        int nt = 0;
        char *token = strtok(line, " ");
        while (token && nt < MAX_ARGS) {
            args[nt++] = token;
            token = strtok(NULL, " ");
        }

        if (nt == 0) continue;

        if (strcmp(args[0], "LIST") == 0) {
            cmd_list();
        } 
        else if (strcmp(args[0], "GET") == 0) {
            if (nt < 2) printf("Usage: GET <filename>\n");
            else cmd_get(args[1]);
        } 
        else if (strcmp(args[0], "createtracker") == 0) {
            cmd_createtracker(args, nt);
        } 
        else if (strcmp(args[0], "updatetracker") == 0) {
            cmd_updatetracker(args, nt);
        } 
        else if (strcmp(args[0], "quit") == 0 || strcmp(args[0], "exit") == 0) {
            printf("Shutting down peer...\n");
            break;
        } 
        else {
            printf("Unknown command: %s\n", args[0]);
            printf("Available: LIST, GET <file>, createtracker <file>, updatetracker <file>, quit\n");
        }
    }

    return 0;
}
