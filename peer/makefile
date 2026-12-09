CC       ?= gcc
CFLAGS   ?= -O2 -Wall -Wextra
CFLAGS   += -std=gnu11 -pthread
CPPFLAGS ?= -I../common
LDFLAGS  ?=
LDFLAGS  += -pthread
LDLIBS   ?=

SRCS := peer.c commands.c config.c md5util.c net.c p2p_util.c p2p_server.c p2p_client.c

OBJDIR := build
OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(SRCS)) $(OBJDIR)/md5.o
DEPS := $(OBJS:.o=.d)

.PHONY: all clean

all: peer

peer: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJDIR):
	mkdir -p $@

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

$(OBJDIR)/md5.o: ../common/md5.c | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

clean:
	rm -rf $(OBJDIR) peer peer1 peer2 peer3 *.o

-include $(DEPS)
