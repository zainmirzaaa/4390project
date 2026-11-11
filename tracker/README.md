# Tracker Server (Role 1)

## Build and run
```
make -f makefile
./tracker            # reads ./sconfig
./tracker myconfig   # or a different config file
```

`sconfig` format:
```
3490        <- port the tracker listens on
torrents    <- folder where .track files are stored (created if missing)
900         <- optional: seconds without an update before a peer is "dead" (default 900)
```

Before the final demo, run `make clean-torrents` (the tracker must start with no tracker files).
Before zipping for submission, run `make clean` (no compiled files allowed).

## Manual testing with netcat
```
echo "REQ LIST" | nc localhost 3490
echo "createtracker movie1.avi 109283519 Ghost_DVD_Rip c68c2ee8bfca4e898b396e7a935a1d92 127.0.0.1 2097" | nc localhost 3490
echo "updatetracker movie1.avi 0 1024 127.0.0.1 2098" | nc localhost 3490
echo "GET movie1.avi.track" | nc localhost 3490
```
(On Linux use `nc -q 1` if nc doesn't exit on its own. On a Mac plain `nc` works.)

## What peers (Roles 2-4) need to know
- Send one command per connection, ending in `\n`. The tracker replies and closes the socket.
- Commands work with or without the `< >` brackets and in any letter case.
- Replies always have the `< >` brackets and end in `\n`, exactly as the spec shows:
  - `<createtracker succ>` / `<createtracker fail>` / `<createtracker ferr>`
  - `<updatetracker NAME succ>` / `<updatetracker NAME fail>` / `<updatetracker NAME ferr>`
  - `<REP LIST X>`, then `<i name size md5>` per file, then `<REP LIST END>`
  - `<REP GET BEGIN>`, then the raw tracker file lines (no brackets), then `<REP GET END md5>`
- The md5 in `REP GET END` is the MD5 of the tracker file text between BEGIN and END. Hash those
  bytes (including each line's `\n`) to verify. `md5.c`/`md5.h` can be reused in the peer for this
  and for hashing shared files in createtracker.
- `GET` for a tracker file that doesn't exist returns `<GET invalid>` (the spec doesn't say, so we picked this).
- Description is one token (use `_` for spaces). If someone types spaces, the tracker joins the words with `_`.
- The createtracker peer is a seed, so its entry is stored as `ip:port:0:filesize:timestamp`.
- updatetracker fails if `start > end` or `end > filesize`.
- Dead peers (no update within the timeout) are removed whenever any updatetracker comes in for that file.

## Design
- Main thread: bind, listen, accept loop. Each connection is handed to a new detached pthread
  (`peer_handler`) that handles one request, replies, closes, and exits.
- One mutex (`g_file_lock`) protects all tracker file reads and writes so concurrent
  updates can't corrupt a file. createtracker uses `O_EXCL` so two peers creating the
  same tracker at once get exactly one `succ` and one `ferr`.
- updatetracker rewrites the file to a `.tmp` and renames it over the original, so a crash
  mid-write never leaves a half-written tracker file.
- File names from the network are checked (no `/`, `..`, `:`) so nobody can write outside `torrents/`.
- A client that connects and sends nothing is dropped after 10 seconds.

## External code
- MD5 (`md5.c`) written from RFC 1321: https://www.rfc-editor.org/rfc/rfc1321 and
  https://en.wikipedia.org/wiki/MD5#Pseudocode
- Socket setup based on Beej's Guide to Network Programming: https://beej.us/guide/bgnet/
