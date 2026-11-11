# Top-level makefile - builds the tracker and three peer executables (peer1, peer2, peer3)
#
#   make -f makefile                          build everything + create default configs
#   make -f makefile TRACKER_IP=192.168.1.20  same, but peers point at the tracker machine
#   make -f makefile clean                    remove executables (configs/shared files are kept)

CC = gcc
CFLAGS = -Wall -Wextra -O2 -pthread
LDLIBS = -lm
TRACKER_IP ?= 127.0.0.1
TRACKER_PORT ?= 3490
PEERS = peer1 peer2 peer3
PEER_EXES = $(addsuffix /peer,$(PEERS))

all: tracker $(PEER_EXES) configs

tracker: tracker.c md5.c md5.h common.h
	$(CC) $(CFLAGS) -o $@ tracker.c md5.c $(LDLIBS)

# one rule builds all three: same peer.c, executable placed in each peer folder
$(PEER_EXES): peer.c md5.c md5.h common.h
	mkdir -p $(@D)/shared $(@D)/cache
	$(CC) $(CFLAGS) -o $@ peer.c md5.c $(LDLIBS)

# create config files only if they do not exist yet (never overwrites your edits)
configs:
	@mkdir -p torrents
	@[ -f sconfig ] || printf '%s\n' $(TRACKER_PORT) torrents 900 > sconfig
	@n=0; for p in $(PEERS); do \
	  n=$$((n+1)); mkdir -p $$p/shared $$p/cache; \
	  [ -f $$p/clientThreadConfig.cfg ] || printf '%s\n' $(TRACKER_PORT) $(TRACKER_IP) 900 > $$p/clientThreadConfig.cfg; \
	  [ -f $$p/serverThreadConfig.cfg ] || printf '%s\n' $$((2000+n)) shared > $$p/serverThreadConfig.cfg; \
	done

clean:
	rm -f tracker $(PEER_EXES)

.PHONY: all configs clean
