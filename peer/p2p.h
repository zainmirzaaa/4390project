#ifndef P2P_H
#define P2P_H

#define CHUNK_SIZE 1024

#define SEGMENT_SIZE 65536

#define MAX_PEERS 16

#define P2P_CHUNK_DELAY_ENV "P2P_CHUNK_DELAY_US"

void p2p_set_id(const char *id);

void p2p_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int p2p_start_server(int port, const char *shared_dir);

int p2p_download(const char *track_path, const char *shared_dir,
                 const char *my_ip, int my_port);

#endif
