#!/usr/bin/env bash
# demo.sh - final demo starter script (CS 4390 P2P project)
#
# Timeline (from the final demo guidelines):
#   0:00  tracker (empty torrents/) + Peer1 (small file) + Peer2 (large file)
#   0:30  Peers 3-8 start: LIST, then GET + download both files
#   1:30  Peers 9-13 start and do the same, then Peer1 and Peer2 are stopped
# Every peer gets its own folder under demo_run/ with its own config files and
# shared folder, so they behave like separate machines.
#
# Run: bash demo.sh   (or ./demo.sh after chmod +x demo.sh)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEMO_DIR="$ROOT_DIR/demo_run"
PIDS=()

cleanup() {
    echo ""
    echo "Cleaning up background processes..."
    for pid in "${PIDS[@]:-}"; do
        if kill -0 "$pid" 2>/dev/null; then
            kill "$pid" 2>/dev/null || true
        fi
    done
    wait 2>/dev/null || true
}
trap cleanup INT TERM EXIT

cd "$ROOT_DIR"

make
rm -f tracker/torrents/*.track tracker/torrents/*.tmp

rm -rf "$DEMO_DIR"
for i in $(seq 1 13); do
    pdir="$DEMO_DIR/peer$i"
    mkdir -p "$pdir/shared"
    printf '3490\n127.0.0.1\n10\n' > "$pdir/clientThreadConfig.cfg"
    printf '%d\nshared\n' "$((7000 + i))" > "$pdir/serverThreadConfig.cfg"
done

dd if=/dev/urandom of="$DEMO_DIR/peer1/shared/small.txt" bs=1024 count=16 2>/dev/null
dd if=/dev/urandom of="$DEMO_DIR/peer2/shared/large.bin" bs=1024 count=8192 2>/dev/null

# demo slowdown: 11 ms per 1 KB chunk per downloading peer, so the 8 MB file
# takes about 90 s to download (spec: at least 1 min 20 s)
export P2P_CHUNK_DELAY_US=11000

# tracker config for the demo: port, shared folder, and a 30 s dead-peer timeout
# (3x the peers' 10 s update interval) so Peer1/Peer2 are dropped soon after they stop
printf '3490\ntorrents\n30\n' > "$DEMO_DIR/sconfig"

echo "=== 0:00  starting tracker, Peer1 (small.txt) and Peer2 (large.bin) ==="
(cd "$ROOT_DIR/tracker" && exec ./tracker "$DEMO_DIR/sconfig") &
PIDS+=($!)
sleep 1

(cd "$DEMO_DIR/peer1" && exec "$ROOT_DIR/peer/peer" --id Peer1 --seed) &
PEER1_PID=$!
PIDS+=("$PEER1_PID")

(cd "$DEMO_DIR/peer2" && exec "$ROOT_DIR/peer/peer" --id Peer2 --seed) &
PEER2_PID=$!
PIDS+=("$PEER2_PID")

sleep 30

echo "=== 0:30  starting Peers 3-8 ==="
for i in $(seq 3 8); do
    (cd "$DEMO_DIR/peer$i" && exec "$ROOT_DIR/peer/peer" --id "Peer$i" --auto) &
    PIDS+=($!)
done

sleep 60

echo "=== 1:30  starting Peers 9-13, then stopping Peer1 and Peer2 ==="
for i in $(seq 9 13); do
    (cd "$DEMO_DIR/peer$i" && exec "$ROOT_DIR/peer/peer" --id "Peer$i" --auto) &
    PIDS+=($!)
done

if kill -0 "$PEER1_PID" 2>/dev/null; then
    kill "$PEER1_PID" 2>/dev/null || true
fi
echo "Peer1 terminated"

if kill -0 "$PEER2_PID" 2>/dev/null; then
    kill "$PEER2_PID" 2>/dev/null || true
fi
echo "Peer2 terminated"

while true; do
    all_done=1
    for i in $(seq 3 13); do
        if [ ! -f "$DEMO_DIR/peer$i/shared/small.txt" ] || \
           [ ! -f "$DEMO_DIR/peer$i/shared/large.bin" ] || \
           [ -f "$DEMO_DIR/peer$i/shared/.cache/small.txt.track" ] || \
           [ -f "$DEMO_DIR/peer$i/shared/.cache/large.bin.track" ]; then
            all_done=0
            break
        fi
    done
    if [ "$all_done" -eq 1 ]; then
        echo "=== All peers (3-13) finished downloading small.txt and large.bin ==="
        break
    fi
    sleep 2
done