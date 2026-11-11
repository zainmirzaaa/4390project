#ifndef COMMANDS_H
#define COMMANDS_H

void cmd_list(void);
int cmd_get(const char *name);
void cmd_createtracker(char **t, int nt);
void cmd_updatetracker(char **t, int nt);

#endif
