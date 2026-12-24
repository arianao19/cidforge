# cidforge design

## Goal

Store files as IPFS blocks on local disk, so that the CIDs cidforge prints
are the CIDs Kubo prints for the same bytes and settings, and so that no
byte read from the store reaches a caller unless it hashes to the CID that
named it, from disk or from a peer.

## Modules

| Module | Job | Takes input from |
|---|---|---|
| `cid` | varint, multihash, CID binary and text, errors, limits | disk, command line |
| `sha256` | FIPS 180-4 SHA-256 | |
| `dagpb` | PBNode, PBLink and UnixFS Data, encode and decode | disk |
| `import` | chunker and balanced DAG builder | the file being added |
| `fdio` | whole reads and writes on a descriptor | |
| `store` | block files: put, get, check, sweep | disk |
| `dag` | file DAG reader for `cat`, `verify` and `fetch` | the store |
| `http` | HTTP/1.1 request and response heads | the network |
| `net` | sockets, `serve`, `fetch` | the network |
| `cidforge.c` | the command | command line |

Import hands each block to a callback (`cf_put_fn`); the store is one
callback, a test sink that only hashes is another. Readers take a
`cf_store`. `fetch` is the DAG reader with a hook: a block missing from the
store, or failing its hash there, is first fetched and stored, then read
back and re-hashed like any other.

## On-disk layout

```
ROOT/VERSION              "cidforge store 1\n"
ROOT/blocks/XY/CID        one block, its bytes and nothing else
ROOT/tmp/PID.SEQ          a block being written
```

- `CID` is the block's CIDv1 in base32 lower, 59 characters
  (`bafkrei...` raw, `bafybei...` dag-pb). A CIDv0 names the same file as
  its CIDv1.
- `XY` is the two characters before the last of the name: flatfs's
  `next-to-last/2`. The last character carries only 3 bits of the digest,
  the two before it 10, so blocks spread over 1024 directories.
- The file holds the block bytes only: no header, no length, no checksum
  besides the name. The name is the checksum.
- Names are all lowercase ASCII, so case-insensitive filesystems (macOS,
  Windows) hold them unchanged.

Why the full CID and not the multihash, as flatfs does: the same bytes as
raw and as dag-pb are different blocks to a reader, and a name that carries
the codec lets `verify` check a file without any outside index.

Why one file per block: a block is written once and never changed, so the
filesystem's own rename is the only atomic step needed, and any tool can
inspect the store. The cost is one inode per block: a 1 GiB file of 256 KiB
chunks is about 4100 files.

## Invariants

1. A file under `blocks/` at a block's name holds that block, whole, or the
   reader treats it as corrupt. Nothing outside `blocks/` is ever read as a
   block.
2. `cf_store_get` returns bytes only after hashing them and comparing the
   digest with the CID asked for. The buffer it hashes is the buffer it
   returns: a file changed after the check cannot change what the caller
   gets.
3. `cf_store_put` hashes the bytes against the CID before writing, so the
   store never holds a block under a wrong name by its own doing.
4. Every decoder takes a pointer and a length and reads nothing outside
   them; every length field is checked against the bytes left before use.
5. A decoder accepts only the canonical encoding: minimal varints, dag-pb
   fields in the order the spec gives, each once. So a decoded node encodes
   back to the same bytes, and one block has one meaning.
6. The DAG reader writes a node's bytes only after the node passed its hash
   and its checks, and after its parent's claim of its size was compared
   with the node's own total. On error, the output so far is a prefix of the
   file the verified nodes describe.
7. Memory is bounded by limits in `cid.h`: `CF_BLOCK_MAX` per block,
   `CF_DEPTH_MAX` levels when reading, `CF_LINKS_MAX` links per level when
   importing.

## Writing a block

1. Hash the bytes; refuse them if they do not match the CID.
2. If the block's file exists and passes its hash, sync `blocks/XY/` and
   stop: blocks are immutable, and the writer that renamed it may not have
   synced yet. If it fails its hash, go on and replace it: `block put` or
   `add` of the good bytes repairs a store.
3. All 1024 shards are made, and `blocks/` synced, when the store is
   made, before `VERSION` is written; a directory with another `VERSION` is
   refused before anything is made in it. Why up front: a writer that found
   a shard just made by another could not tell whether its entry was on
   disk. The next `add`, `block put` or `fetch` makes a missing shard
   again, and syncs `blocks/`.
4. Create `tmp/PID.SEQ` with `O_EXCL`, lock it (`F_SETLK`), write, sync.
   On macOS `fsync` stops at the drive's cache: `F_BARRIERFSYNC` here puts
   the bytes on disk before the rename, and `F_FULLFSYNC` on the directory
   in step 5 flushes both. If either fails for any reason but lack of
   support, the write fails: a later `fsync` could return 0 for data
   already lost.
5. Rename it to `blocks/XY/CID`, close it, sync `blocks/XY/`. A close error
   is reported, after the sync.

On Windows the rename is `MoveFileExW` with `MOVEFILE_WRITE_THROUGH`, or,
when a reader has the target open, a write-through POSIX rename, and
directories are not synced: NTFS journals the rename, and a directory
cannot be flushed without write access to it.

## Failure model

| Event | Result |
|---|---|
| Crash or power loss before the rename | the name does not exist; a temp file may be left in `tmp/` |
| Crash after the rename, before the directory sync | the name may be gone after power loss; the block is simply missing and can be added again |
| Disk returns wrong bytes, or a file is edited or truncated | the hash fails; `cat` and `block get` exit 3 naming the block; `verify` lists it |
| A block is deleted | `cat` exits 4 naming it; `verify CID` lists it |
| A file that is not a block appears under `blocks/` | never read as a block; `verify` lists it |
| Disk full or read-only store | `add` and `block put` exit 1 when they have a block to write (blocks already present need no write); nothing half-written is visible; reads still work |
| A symbolic link in the store | not followed in the place of a block or `VERSION`: both open with `O_NOFOLLOW`; followed in the place of a shard, where the hash still guards what is read; `verify` reports links in `blocks/` and does not sweep a `tmp/` that is one |
| A FIFO in the place of a block or `VERSION` | opened with `O_NONBLOCK`, so no reader waits on it; not a block, or not a store |
| Two writers add the same block | each writes its own temp file; both renames give the same content |

Temp files left by a crash are ignored by every reader. `verify` (of the
whole store) removes them: it removes only a regular file whose name is a
temp name (`PID.SEQ`) and whose lock it can take, which a live writer holds
from create to rename. Anything else in `tmp/` stays. If a sweep
wins the race between a writer's create and its lock, the writer's rename
fails with ENOENT and the writer starts over with a new temp file.

Not covered: a filesystem that reorders a rename before the data it names
despite the sync (the sync is there to forbid that), and corruption of
filesystem metadata itself.

## Import

`ipfs add --cid-version=1` with Kubo's defaults turns a file into:

- leaves: each chunk of 262144 bytes (the last one shorter) as a raw
  block. An empty file is one empty raw block.
- inner nodes: dag-pb with one link per child (Hash = the child's CIDv1,
  Name = empty string, present; Tsize = the child's block size plus all
  Tsizes under it) and Data = UnixFS `{Type: File, filesize, blocksizes}`
  with one blocksize per child: the file bytes under that child. On the
  wire the links come first, then Data.
- the tree: balanced, children filled left to right, at most 174 per node.
  A file of one chunk is that leaf; otherwise the tree has the fewest levels
  that hold all leaves, and the last node of a level may have one child.

The builder keeps one array of up to 174 links per level. A link goes to
level 0 per leaf; when a level is full and one more link arrives, the level
becomes a node, linked from the level above. At the end every level but the
top becomes a node, and the top, now one link, is the root. This yields the
same tree as Kubo's recursive `balanced.Layout`, which `test_import`
checks with Kubo's own CIDs for one, two, three and four levels.

## Reading a file

The reader walks depth first. For each CID it reads and re-hashes the
block, then:

- raw: the bytes are file data;
- dag-pb: the node must decode, hold UnixFS Data of type File (or the
  legacy Raw), have one blocksize per link, no blocksize of 0, and a
  filesize (0 if absent) equal to its inline data plus its blocksizes,
  links with empty names, a 32-bit mode and a valid mtime if present. Its
  inline data
  comes first, then each child in order.

Before a block yields any byte, its total is compared with the blocksize
its parent gave it. A mismatch is reported against the parent: the child
may be correct where other parents use it.

`cat` stops at the first problem. `verify CID` reports each bad or missing
block and goes on with its siblings. Sizes are checked from the top down,
so a bad subtree never makes its ancestors look wrong.

Why refuse a blocksize of 0: without it, a node of 174 links to an empty
subtree, nested 32 deep, would make a walk visit 174^32 nodes while writing
nothing. With it, every leaf visited yields at least one byte, so the work
is at most the output times the depth.

## Network

### Wire subset

Raw block responses of the IPFS trustless gateway over HTTP/1.1, nothing
else (README.md lists the statuses and headers):

- Heads are parsed by `http.c` from hostile bytes: lines end in CRLF;
  obsolete folding, bare LF, whitespace before a colon and control bytes
  other than HT are refused. A head ends at the first CRLF CRLF within 8192
  bytes.
- Requests have no body: a `Content-Length` other than 0, or any
  `Transfer-Encoding`, is 400. So the end of a request is always the end of
  its head, and request smuggling has nothing to work with.
- Responses are framed by `Content-Length` only; `fetch` refuses chunked
  coding. A gateway answering raw blocks knows their length; Kubo sends it.
- `fetch` asks for one block at a time and reads exactly `Content-Length`
  bytes into a buffer of `CF_BLOCK_MAX`. Bytes that arrive with the head
  beyond `Content-Length` are a protocol error; bytes that arrive later
  are read as the start of the next response, which then fails to parse.

### Server

One thread, one `poll` over the listening socket and up to 64 connections,
all nonblocking. Each connection holds an 8 KiB request buffer, a response
head and the block being sent (at most 2 MiB): about 9 KiB plus the block,
so 64 connections stay under 150 MiB in the worst case. At 64 the listener
is not polled, and new connections wait in the kernel's backlog. When
`accept` runs out of descriptors the listener rests for 100 ms, as the
pending connection would keep it readable and the loop would spin.

Deadlines are taken from the clock when progress happens, not once per
`poll`: a response gets the full 10 s from when it is ready, and a
connection whose deadline passed while others in the same batch were
served is dropped before it is served.

A connection reads a request only while no response is being sent, so a
client that pipelines gets its answers in order and cannot make the server
buffer more than one response. Timeouts: the request head must be whole
within 10 s of the accept or of the previous response; a response that
makes no progress for 10 s is dropped. An error in the request itself
closes the connection after the response; a block that is missing or bad
does not. Before closing, the server shuts its write side and reads what
the client still sends for up to 2 s: closing a socket with unread input
sends a reset, which can destroy the response before the client reads it.

The store re-hashes each block as it reads it (`cf_store_get`); a block
that fails is answered with 500 and named on stderr, never sent.

### Client

`fetch` keeps one connection per peer, opened on demand. A request on a
kept connection that fails before any response byte is retried once on a
new connection: the peer may have closed it while idle. The connect, and then
each whole response, must each finish within `--timeout`; the clock is
read before every socket call, so a peer that always has a little data
ready cannot stretch a response. A name with several addresses shares the
connect's time among them, so one that never answers leaves time for the
next. Name resolution is outside the timeout.

| Peer event | Result |
|---|---|
| connect refused, timeout, reset, short body | that peer fails this block; after three in a row it is skipped for the run |
| 404 | that peer does not have the block; the next is asked |
| other status, bad head, `Transfer-Encoding`, no or bad `Content-Length`, wrong `Content-Type` | refused; the peer is not asked again |
| `Content-Length` over 2 MiB | refused before the body is read; the peer is not asked again |
| bytes that do not hash to the CID | refused, never stored; the peer is not asked again |
| every peer fails | `fetch` stops at that block, exit 3, 4 or 1 (README.md) |

A fetched block passes the same checks as one read from disk: the store
hashes it on put and again on read, and the DAG reader checks each node's
sizes before going below it. A peer can therefore make `fetch` fail, or
waste up to three timeouts in a row (more if they alternate with good
blocks), but cannot make it store or yield a
wrong byte. What it can still do: answer each request just inside the
timeout, which slows `fetch` without failing it, or refuse blocks it has.

## Error reporting

Library functions return `enum cf_err`; `CF_E_IO` leaves `errno` set. The
command maps them to the exit codes in README.md and names the block or
file concerned in every message.

## Windows

`os.h` and `os_win.c` map the POSIX calls the code makes (open, read,
write, fsync, fcntl locks, rename, mkdir, readdir, ...) to Win32, with
UTF-8 paths and arguments, and binary stdin and stdout. They are a subset
of etherforge's `wirebus/os.h` and `os_win.c` (ISC, same author), plus
`opendir`/`readdir` over `FindFirstFileW`. Sockets are Winsock, numbered in
the same space as file handles and told apart by a table, as in wirebus;
`poll` is `WSAPoll`. POSIX builds never include them.

## Compatibility

From the first release on, later versions keep to this:

- A store with `cidforge store 1` stays readable. A change an older cidforge
  would misread, such as a new hash or codec, gets a new `VERSION`, and the
  older one then refuses the store without touching it.
- The same input and options give the same CID. If IPFS or Kubo change their
  defaults, that becomes an option here, not a new default.
- Commands, options and exit codes keep their meaning, and so does what goes
  to stdout, except the reason texts of `verify`. Messages on stderr are for
  people and may change.
- The wire is a subset of the public trustless gateway, with nothing of our
  own in it.

The headers in `src/` are not a stable interface; `make install` leaves them
out. `test_cli.sh` holds a store written by the first version, byte by byte.

## Notes for changes

Nothing is made on disk until the arguments, the input and `VERSION` check
out. A new store gets its `VERSION` last, so a store that has one has its
whole layout. `put` syncs the shard directory even when the block was already
there, because the caller is told the block is safe.

Power loss was simulated on 2026-12-24 with Linux's dm-log-writes: 4,800 cuts
over ext4 (`data=ordered` and `writeback`), XFS and Btrfs, each dropping a
random part of the writes since the last flush. No file whose `add` had
finished was lost, and `verify` found no bad block. With every sync taken out,
or only the directory sync, the same test lost files on all three. Repeat it
after touching how `store.c` writes.

The BSDs ran under QEMU, whose `blklogwrites` records the same log, 60 or 80
cuts for each filesystem. With the writes kept in order nothing was lost on
FreeBSD UFS and ZFS, NetBSD FFS and OpenBSD FFS1. With the disk's cache lost,
only ZFS and NetBSD's `log` kept everything. OpenBSD FFS2 lost files even in
order: `fsync` does not write the cylinder group, and `fsck` then takes new
inodes for unallocated. A C program without cidforge lost 1,375 of 1,500
synced files that way. NetBSD's `FDISKSYNC` is not used: it needs a descriptor
open for writing, which a directory never has, and `log` does the job.

A disk that ignores flushes lost files everywhere it was tried. `cat` still
never returned wrong bytes. macOS and Windows have not been tested.

Save `errno` before a `close` or `free` if it is still to be printed. Set
socket options whose default differs between systems, as `IPV6_V6ONLY` does.
Do not name a header in `src/` after a system one (`io.h`): `-Isrc` hides the
system's on Windows.

Things that look like bugs but were left alone:

- A directory with `blocks/` and no `VERSION` becomes a store. An interrupted
  creation looks the same and has to be able to finish.
- A link in the place of a shard is followed. Refusing it safely would take
  `openat` everywhere, and the hash guards the bytes anyway.
- `add`, `block put` and `fetch` try to make all 1024 shards on every run. It
  takes a few milliseconds and brings back a lost one.
- `fetch` has one block in flight. On a fast link the disk flush is the slow
  part. On a slow link it is the round trip, so measure there before adding
  a pipeline.
- `serve` has no `pledge` or Capsicum. It listens on loopback by default and
  parses little; add one when somebody runs it exposed.

The version is in `src/cidforge.c`; a release drops its `-dev`.

A bug fix needs a test that fails without it, and a new decoder needs a
harness in `fuzz/`. CI does not run `tests/kubo_check.sh` or
`tests/kubo_net.sh`. Run them by hand after touching the import, the formats
or the network code.
