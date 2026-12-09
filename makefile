TRACKER_IP   ?= 127.0.0.1
TRACKER_PORT ?= 3490
PEERS        := peer1 peer2 peer3
PEER_EXES    := $(addsuffix /peer,$(PEERS))

.PHONY: all tracker/tracker peer/peer configs clean

all: tracker/tracker peer/peer $(PEER_EXES) configs

tracker/tracker:
	$(MAKE) -C tracker

peer/peer:
	$(MAKE) -C peer

peer1/peer: peer/peer
	@mkdir -p peer1/shared
	cp $< $@

peer2/peer: peer/peer
	@mkdir -p peer2/shared
	cp $< $@

peer3/peer: peer/peer
	@mkdir -p peer3/shared
	cp $< $@

configs:
	@mkdir -p tracker/torrents
	@[ -f tracker/sconfig ] || printf '%s\n' $(TRACKER_PORT) torrents 900 > tracker/sconfig
	@n=0; for p in $(PEERS); do \
	  n=$$((n+1)); \
	  mkdir -p $$p/shared; \
	  [ -f $$p/clientThreadConfig.cfg ] || printf '%s\n' $(TRACKER_PORT) $(TRACKER_IP) 30 > $$p/clientThreadConfig.cfg; \
	  [ -f $$p/serverThreadConfig.cfg ] || printf '%s\n' $$((7000+n)) shared > $$p/serverThreadConfig.cfg; \
	done

clean:
	$(MAKE) -C tracker clean
	$(MAKE) -C peer clean
	rm -rf $(PEERS) demo_run
	rm -f tracker/torrents/*.track tracker/torrents/*.tmp *.tmp
