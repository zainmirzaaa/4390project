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
 
// Name printed in front of every log line
void p2p_set_id(const char *id);
 
// Log line, thread safe
void p2p_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
 
// Server side
int p2p_start_server(int port, const char *shared_dir);
 
// Client side
int p2p_download(const char *track_path, const char *shared_dir,
                 const char *my_ip, int my_port);
 
#endif
