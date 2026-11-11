#ifndef NET_H
#define NET_H

#include <stddef.h>

int tracker_request(const char *msg, char **reply, size_t *n);
int shared_path(const char *name, char *path, size_t size);

#endif
