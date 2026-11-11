# Top-level makefile: builds everything
# make        -> builds the tracker (and the peer once it is added)
# make clean  -> removes all compiled files

all:
	$(MAKE) -C tracker

clean:
	$(MAKE) -C tracker clean

.PHONY: all clean
