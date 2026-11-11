#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int tracker_request(const char *msg, char **reply, size_t *n) {
    printf("\n[MOCK NETWORK] Your code formatted this string to send:\n>> %s", msg);
    
    const char *fake_reply = "<createtracker succ>\n";
    *reply = strdup(fake_reply);
    *n = strlen(fake_reply);
    return 0;
}

int shared_path(const char *name, char *path, size_t size) {
    snprintf(path, size, "%s", name);
    return 0;
}