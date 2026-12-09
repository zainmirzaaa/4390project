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

clean:
	rm -f tracker *.o

clean-torrents:
	rm -f torrents/*.track torrents/*.tmp

.PHONY: all clean clean-torrents
