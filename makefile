# Top-level makefile - builds the tracker and three peer executables (peer1, peer2, peer3)
#
#   make -f makefile                          build everything + create default configs
#   make -f makefile TRACKER_IP=192.168.1.20  same, but peers point at the tracker machine
#   make -f makefile clean                    remove executables (configs/shared files are kept)
