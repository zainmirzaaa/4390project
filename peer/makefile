# Top-level makefile - builds the tracker and three peer executables (peer1, peer2, peer3)
#
#   make -f makefile                          build everything + create default configs
#   make -f makefile TRACKER_IP=192.168.1.20  same, but peers point at the tracker machine
#   make -f makefile clean                    remove executables (configs/shared files are kept)

# Build three instances of the same peer program.
# Each executable can be run with a different configuration file.

CC       ?= gcc
CFLAGS   ?= -O2 -Wall -Wextra
CFLAGS   += -std=gnu11 -pthread
CPPFLAGS ?=
LDFLAGS  ?=
LDFLAGS  += -pthread
LDLIBS   ?= -lcrypto

# The uploaded peer entry point is named "peer.c".
PEER_MAIN := peer.c

# mock_net.c is the current stand-in for tracker networking.
# When the real network implementation is ready, use:
#   make clean && make NET_SOURCE=net.c
NET_SOURCE ?= mock_net.c
COMMON_SRCS := commands.c config.c md5util.c $(NET_SOURCE)

OBJDIR := build
PEER_OBJ := $(OBJDIR)/peer_main.o
COMMON_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(COMMON_SRCS))
DEPS := $(PEER_OBJ:.o=.d) $(COMMON_OBJS:.o=.d)

.PHONY: all clean

all: peer1 peer2 peer3

# All three binaries are built from the same source/object files.
peer1 peer2 peer3: %: $(PEER_OBJ) $(COMMON_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJDIR):
	mkdir -p $@

$(PEER_OBJ): $(PEER_MAIN) | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

clean:
	rm -rf $(OBJDIR) peer1 peer2 peer3

-include $(DEPS)
