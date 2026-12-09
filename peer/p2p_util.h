#ifndef P2P_UTIL_H
#define P2P_UTIL_H

#include <stddef.h>

void p2p_set_id(const char *id);
void p2p_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int send_all(int fd, const void *buf, size_t len);
int recv_all(int fd, void *buf, size_t len);
int read_line(int fd, char *buf, size_t max);
void strip_brackets(char *s);
int safe_name(const char *s);

#endif
