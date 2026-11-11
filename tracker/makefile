# Tracker server makefile
# Build:  make -f makefile      (or just: make)
# Run:    ./tracker              (reads sconfig in this folder)

CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -pthread -I../common
LDFLAGS = -pthread

all: tracker

tracker: tracker.o md5.o
	$(CC) $(LDFLAGS) -o tracker tracker.o md5.o

tracker.o: tracker.c ../common/md5.h
	$(CC) $(CFLAGS) -c tracker.c

md5.o: ../common/md5.c ../common/md5.h
	$(CC) $(CFLAGS) -c ../common/md5.c -o md5.o

# Remove build output (do this before zipping for submission)
clean:
	rm -f tracker *.o

# Empty the tracker's shared folder (final demo requires no tracker files at start)
clean-torrents:
	rm -f torrents/*.track torrents/*.tmp

.PHONY: all clean clean-torrents
