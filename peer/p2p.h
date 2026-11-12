/* p2p.h - public interface of the peer-to-peer transfer module.
 *
 * Chunk protocol between peers (TCP):
 *   request : <GET filename start_byte length>\n      length must be <= 1024
 *   reply   : <GET succ N>\n + N raw bytes            success
 *             <GET invalid>\n                         length > 1024 or malformed request
 *             <GET ferr>\n                            file not available
 */
#ifndef P2P_H
#define P2P_H
 
#define CHUNK_SIZE   1024    /* spec: max bytes per GET request, enforced by the server */
#define SEGMENT_SIZE 65536   /* unit of work a download thread claims at a time */
#define MAX_PEERS    16
 
/* Name printed in front of every log line, e.g. "peer1" (call once at startup). */
void p2p_set_id(const char *id);
 
/* printf-style log line with the peer id in front. Thread safe. */
void p2p_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
 
/* SERVER SIDE: start a background thread that listens on `port` and serves
 * chunks of files found in `shared_dir` to other peers.
 * Returns 0 on success, -1 if the socket could not be created/bound. */
int p2p_start_server(int port, const char *shared_dir);
 
/* CLIENT SIDE: read the tracker file at `track_path`, then download the file it
 * describes into `shared_dir`, using one thread per listed peer. Entries equal to
 * (my_ip, my_port) are skipped. Dead peers are skipped.
 * Returns 0 if the whole file was received, -1 otherwise. On success the caller
 * should delete the cached tracker file and send updatetracker. */
int p2p_download(const char *track_path, const char *shared_dir,
                 const char *my_ip, int my_port);
 
#endif
